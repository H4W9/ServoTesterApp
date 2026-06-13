#include <furi.h>
#include <furi_hal.h>
#include <furi_hal_pwm.h>
#include <input/input.h>
#include <gui/gui.h>
#include <stdlib.h>
#include <stm32wbxx_ll_tim.h>
#include <stm32wbxx_ll_lptim.h>
#include <stm32wbxx_ll_rcc.h>

// ./fbt.cmd launch_app APPSRC=servotester

#define SCREEN_XRES 128
#define SCREEN_YRES 64
#define MIN_ANGLE 0
#define MAX_ANGLE 180
#define FREQ 50

typedef enum Mode
{
    Manual = 1,
    Center = 2,
    Sweep = 3,
    Momentary = 4,
} Mode;

// Which angle value is selected for editing in Momentary edit mode
typedef enum MomtField
{
    MomtFieldMin = 0,
    MomtFieldMid = 1,
    MomtFieldMax = 2,
} MomtField;

typedef struct App
{
    Gui *gui;
    ViewPort *view_port;
    FuriMessageQueue *event_queue;

    int running;
    Mode mode;
    uint8_t angle;      // live output angle

    uint8_t angle_min;  // Momentary: left-button target
    uint8_t angle_mid;  // Center / Momentary: resting / mid target
    uint8_t angle_max;  // Momentary: right-button target

    MomtField momt_field; // which field is selected in Momentary edit mode
    bool momt_edit;       // true = edit mode, false = run mode
    uint8_t hold_repeats; // counts InputTypeRepeat events while a key is held

    FuriHalPwmOutputId ch_prev;
    FuriHalPwmOutputId ch;
} App;

void input_callback(InputEvent *input_event, void *ctx)
{
    App *app = ctx;
    furi_message_queue_put(app->event_queue, input_event, FuriWaitForever);
}

uint32_t angle_to_compare(uint8_t angle)
{
    /*
        1%:   freq_div: 1280000, prescaler: 19, period: 64000, compare: 640
        3%:   freq_div: 1280000, prescaler: 19, period: 64000, compare: 1920
        5%:   freq_div: 1280000, prescaler: 19, period: 64000, compare: 3200
        7.5%: freq_div: 1280000, prescaler: 19, period: 64000, compare: 4800
        7%:   freq_div: 1280000, prescaler: 19, period: 64000, compare: 4480
        10%:  freq_div: 1280000, prescaler: 19, period: 64000, compare: 6400
        13%:  freq_div: 1280000, prescaler: 19, period: 64000, compare: 8320
        15%:  freq_div: 1280000, prescaler: 19, period: 64000, compare: 9600
        20%:  freq_div: 1280000, prescaler: 19, period: 64000, compare: 12800
    */

    uint32_t min_compare = 1920;
    uint32_t max_compare = 8320;

    if (angle == MIN_ANGLE)
        return min_compare;
    if (angle == MAX_ANGLE)
        return max_compare;

    return min_compare + floor(((float)angle / (float)MAX_ANGLE) * (max_compare - min_compare));
}

void render_callback(Canvas *const canvas, void *ctx)
{
    App *app = ctx;

    canvas_set_color(canvas, ColorWhite);
    canvas_draw_box(canvas, 0, 0, SCREEN_XRES - 1, SCREEN_YRES - 1);
    canvas_set_color(canvas, ColorBlack);
    canvas_set_font(canvas, FontSecondary);

    // ---- Dark header bar ----
    uint8_t header_h = 12;
    canvas_draw_box(canvas, 0, 0, SCREEN_XRES, header_h);

    // Vertical divider for full screen height
    canvas_set_color(canvas, ColorBlack);
    canvas_draw_line(canvas, 59, header_h, 59, SCREEN_YRES - 1);
    // Divider inside header drawn white to show through the dark bar
    canvas_set_color(canvas, ColorWhite);
    canvas_draw_line(canvas, 59, 0, 59, header_h - 1);

    // ---- Left column: mode list (tightened to fit 4 modes) ----
    uint8_t mode_base_x = 20;
    canvas_draw_str(canvas, mode_base_x, 10, "Mode");
    canvas_set_color(canvas, ColorBlack);
    canvas_draw_str(canvas, mode_base_x, 24, "Manual");
    canvas_draw_str(canvas, mode_base_x, 36, "Center");
    canvas_draw_str(canvas, mode_base_x, 48, "Sweep");
    canvas_draw_str(canvas, mode_base_x, 60, "Momnt");

    uint8_t selector_base_x = 5;
    uint8_t r = 4;
    uint8_t correction = r;

    if (app->mode == Manual)
        canvas_draw_disc(canvas, selector_base_x, 24 - correction, r);
    else
        canvas_draw_circle(canvas, selector_base_x, 24 - correction, r);

    if (app->mode == Center)
        canvas_draw_disc(canvas, selector_base_x, 36 - correction, r);
    else
        canvas_draw_circle(canvas, selector_base_x, 36 - correction, r);

    if (app->mode == Sweep)
        canvas_draw_disc(canvas, selector_base_x, 48 - correction, r);
    else
        canvas_draw_circle(canvas, selector_base_x, 48 - correction, r);

    if (app->mode == Momentary)
        canvas_draw_disc(canvas, selector_base_x, 60 - correction, r);
    else
        canvas_draw_circle(canvas, selector_base_x, 60 - correction, r);

    // ---- Right column: Angle / Min / Mid / Max ----
    uint8_t angle_base_x = 70;
    uint8_t cur_x = angle_base_x - 6; // x for the '>' cursor

    // Row y positions match the mode label y positions exactly
    uint8_t row_angle = 10;
    uint8_t row_min   = 24;
    uint8_t row_mid   = 36;
    uint8_t row_max   = 48;
    uint8_t row_mmax  = 60;

    // "Angle" header drawn white on dark bar
    canvas_set_color(canvas, ColorWhite);
    canvas_draw_str(canvas, angle_base_x, row_angle, "Angle");
    canvas_set_color(canvas, ColorBlack);
    if (app->mode == Momentary)
    {
        // Pill dimensions: snug around text with 2px side padding, 10px tall
        const char *badge     = app->momt_edit ? "EDIT" : "RUN";
        uint8_t text_w        = app->momt_edit ? 20 : 18; // EDIT=4*5px, RUN=3*6px
        uint8_t pill_w        = text_w + 4;               // 2px padding each side
        uint8_t pill_h        = 10;
        uint8_t pill_y        = 1;
        uint8_t pill_x        = SCREEN_XRES - pill_w - 2; // flush to right edge
        uint8_t text_x        = pill_x + 2;               // centered (2px left pad)
        uint8_t text_y        = pill_y + pill_h - 2;      // baseline inside pill

        // White filled box
        canvas_set_color(canvas, ColorWhite);
        canvas_draw_box(canvas, pill_x, pill_y, pill_w, pill_h);

        // Clip corners black to fake rounding (1px corner cut)
        canvas_set_color(canvas, ColorBlack);
        canvas_draw_dot(canvas, pill_x,              pill_y);
        canvas_draw_dot(canvas, pill_x + pill_w - 1, pill_y);
        canvas_draw_dot(canvas, pill_x,              pill_y + pill_h - 1);
        canvas_draw_dot(canvas, pill_x + pill_w - 1, pill_y + pill_h - 1);

        // Black text on white pill
        canvas_draw_str(canvas, text_x, text_y, badge);
    }

    char buf[16];

    // Act row (live output angle)
    canvas_draw_str(canvas, angle_base_x, row_min, "Act");
    snprintf(buf, sizeof(buf), "%3u", app->angle);
    canvas_draw_str(canvas, angle_base_x + 20, row_min, buf);

    // Min row
    canvas_draw_str(canvas, angle_base_x, row_mid, "Min");
    snprintf(buf, sizeof(buf), "%3u", app->angle_min);
    canvas_draw_str(canvas, angle_base_x + 20, row_mid, buf);
    if (app->mode == Momentary && app->momt_edit && app->momt_field == MomtFieldMin)
        canvas_draw_str(canvas, cur_x, row_mid, ">");

    // Mid row
    canvas_draw_str(canvas, angle_base_x, row_max, "Mid");
    snprintf(buf, sizeof(buf), "%3u", app->angle_mid);
    canvas_draw_str(canvas, angle_base_x + 20, row_max, buf);
    if ((app->mode == Momentary && app->momt_edit && app->momt_field == MomtFieldMid) ||
        app->mode == Center)
        canvas_draw_str(canvas, cur_x, row_max, ">");

    // Max row
    canvas_draw_str(canvas, angle_base_x, row_mmax, "Max");
    snprintf(buf, sizeof(buf), "%3u", app->angle_max);
    canvas_draw_str(canvas, angle_base_x + 20, row_mmax, buf);
    if (app->mode == Momentary && app->momt_edit && app->momt_field == MomtFieldMax)
        canvas_draw_str(canvas, cur_x, row_mmax, ">");
}

App *app_alloc()
{
    App *app = malloc(sizeof(App));

    app->gui = furi_record_open(RECORD_GUI);
    app->view_port = view_port_alloc();
    view_port_draw_callback_set(app->view_port, render_callback, app);
    view_port_input_callback_set(app->view_port, input_callback, app);
    gui_add_view_port(app->gui, app->view_port, GuiLayerFullscreen);
    app->event_queue = furi_message_queue_alloc(8, sizeof(InputEvent));

    app->running = 1;
    app->mode = Manual;
    app->ch = FuriHalPwmOutputIdTim1PA7; // A7
    app->angle = 0;

    app->angle_min = 0;
    app->angle_mid = 90;
    app->angle_max = 180;
    app->momt_field = MomtFieldMin;
    app->momt_edit = false;
    app->hold_repeats = 0;

    return app;
}

void app_free(App *app)
{
    furi_assert(app);

    furi_hal_pwm_stop(app->ch);

    view_port_enabled_set(app->view_port, false);
    gui_remove_view_port(app->gui, app->view_port);
    view_port_free(app->view_port);
    furi_record_close(RECORD_GUI);
    furi_message_queue_free(app->event_queue);
    app->gui = NULL;

    free(app);
}

void update_state(App *app, InputKey key, InputType type)
{
    if (key == InputKeyUp && !app->momt_edit)
    {
        if (app->mode == Manual)
        {
            app->angle = app->angle_min;
            app->mode = Momentary;
        }
        else if (app->mode == Center)
        {
            app->mode = Manual;
        }
        else if (app->mode == Sweep)
        {
            app->mode = Center;
        }
        else if (app->mode == Momentary)
        {
            app->mode = Sweep;
        }
    }

    if (key == InputKeyDown && !app->momt_edit)
    {
        if (app->mode == Manual)
        {
            app->mode = Center;
        }
        else if (app->mode == Center)
        {
            app->angle = app->angle_min;
            app->mode = Sweep;
        }
        else if (app->mode == Sweep)
        {
            app->mode = Momentary;
        }
        else if (app->mode == Momentary)
        {
            app->mode = Manual;
        }
    }

    // Step size: 1 normally, 5 after holding for ~1 second (8 repeats)
    uint8_t step = (type == InputTypeRepeat && app->hold_repeats >= 8) ? 5 : 1;

    if (app->mode == Manual)
    {
        if (key == InputKeyRight)
        {
            if (app->angle + step <= MAX_ANGLE)
                app->angle = app->angle + step;
            else
                app->angle = MAX_ANGLE;
        }

        if (key == InputKeyLeft)
        {
            if (app->angle >= step)
                app->angle = app->angle - step;
            else
                app->angle = MIN_ANGLE;
        }
    }

    if (app->mode == Center)
    {
        if (key == InputKeyRight)
        {
            if (app->angle_mid + step <= MAX_ANGLE)
                app->angle_mid = app->angle_mid + step;
            else
                app->angle_mid = MAX_ANGLE;
        }

        if (key == InputKeyLeft)
        {
            if (app->angle_mid >= step)
                app->angle_mid = app->angle_mid - step;
            else
                app->angle_mid = MIN_ANGLE;
        }
    }

    if (app->mode == Momentary && app->momt_edit)
    {
        // Edit mode: Up/Down navigate fields, Left/Right adjust value
        if (key == InputKeyUp)
        {
            if (app->momt_field == MomtFieldMin)
                app->momt_field = MomtFieldMax;
            else if (app->momt_field == MomtFieldMid)
                app->momt_field = MomtFieldMin;
            else if (app->momt_field == MomtFieldMax)
                app->momt_field = MomtFieldMid;
        }
        if (key == InputKeyDown)
        {
            if (app->momt_field == MomtFieldMin)
                app->momt_field = MomtFieldMid;
            else if (app->momt_field == MomtFieldMid)
                app->momt_field = MomtFieldMax;
            else if (app->momt_field == MomtFieldMax)
                app->momt_field = MomtFieldMin;
        }

        uint8_t *field_ptr = NULL;
        if (app->momt_field == MomtFieldMin)       field_ptr = &app->angle_min;
        else if (app->momt_field == MomtFieldMid)  field_ptr = &app->angle_mid;
        else if (app->momt_field == MomtFieldMax)  field_ptr = &app->angle_max;

        if (key == InputKeyRight && field_ptr)
        {
            if (*field_ptr + step <= MAX_ANGLE)
                *field_ptr = *field_ptr + step;
            else
                *field_ptr = MAX_ANGLE;
        }
        if (key == InputKeyLeft && field_ptr)
        {
            if (*field_ptr >= step)
                *field_ptr = *field_ptr - step;
            else
                *field_ptr = MIN_ANGLE;
        }
    }
}

void custom_pwm_set_params(uint32_t freq, uint32_t compare)
{
    furi_assert(freq > 0);
    uint32_t freq_div = 64000000LU / freq;

    uint32_t prescaler = freq_div / 0x10000LU;
    uint32_t period = freq_div / (prescaler + 1);
    // uint32_t compare = period * duty / 100;

    LL_TIM_SetPrescaler(TIM1, prescaler);
    LL_TIM_SetAutoReload(TIM1, period - 1);
    LL_TIM_OC_SetCompareCH1(TIM1, compare);
}

void tick(void *ctx)
{
    App *app = ctx;

    if (!app->running)
        return;
    if (app->mode != Sweep)
        return;

    if (app->angle >= app->angle_max)
    {
        app->angle = app->angle_min;
    }
    else if (app->angle <= app->angle_min)
    {
        app->angle = app->angle_max;
    }

    custom_pwm_set_params(FREQ, angle_to_compare(app->angle));
}

int32_t servotester_app_entry(void *p)
{
    UNUSED(p);

    App *app = app_alloc();

    furi_hal_pwm_start(app->ch, FREQ, angle_to_compare(app->angle));
    custom_pwm_set_params(FREQ, angle_to_compare(app->angle));

    FuriTimer *timer = furi_timer_alloc(tick, FuriTimerTypePeriodic, app);
    furi_timer_start(timer, furi_kernel_get_tick_frequency() / 1);

    InputEvent input;
    while (app->running)
    {
        FuriStatus qstat = furi_message_queue_get(app->event_queue, &input, 100);
        if (qstat == FuriStatusOk)
        {
            if (input.key == InputKeyBack)
            {
                app->running = 0;
                // TODO: handle InputTypeLong
            }
            else if (input.type == InputTypePress || input.type == InputTypeRepeat || input.type == InputTypeRelease)
            {
                // Track repeat count for hold-duration step scaling
                if (input.type == InputTypePress)
                    app->hold_repeats = 0;
                else if (input.type == InputTypeRepeat)
                    app->hold_repeats++;
                else if (input.type == InputTypeRelease)
                    app->hold_repeats = 0;

                // Momentary mode: split behaviour on edit vs run
                if (app->mode == Momentary)
                {
                    if (input.key == InputKeyOk && input.type == InputTypePress)
                    {
                        app->momt_edit = !app->momt_edit;
                        // entering run mode: snap to mid
                        if (!app->momt_edit)
                        {
                            app->angle = app->angle_mid;
                            custom_pwm_set_params(FREQ, angle_to_compare(app->angle));
                        }
                    }
                    else if (!app->momt_edit)
                    {
                        // Run mode: Left/Right are momentary signals
                        if (input.key == InputKeyLeft)
                        {
                            if (input.type == InputTypePress)
                            {
                                app->angle = app->angle_min;
                                custom_pwm_set_params(FREQ, angle_to_compare(app->angle));
                            }
                            else if (input.type == InputTypeRelease)
                            {
                                app->angle = app->angle_mid;
                                custom_pwm_set_params(FREQ, angle_to_compare(app->angle));
                            }
                        }
                        else if (input.key == InputKeyRight)
                        {
                            if (input.type == InputTypePress)
                            {
                                app->angle = app->angle_max;
                                custom_pwm_set_params(FREQ, angle_to_compare(app->angle));
                            }
                            else if (input.type == InputTypeRelease)
                            {
                                app->angle = app->angle_mid;
                                custom_pwm_set_params(FREQ, angle_to_compare(app->angle));
                            }
                        }
                        else if (input.type == InputTypePress)
                        {
                            // Up/Down switch modes as normal
                            update_state(app, input.key, input.type);
                            if (app->mode != Momentary)
                            {
                                app->momt_edit = false;
                                switch (app->mode)
                                {
                                case Manual:
                                    custom_pwm_set_params(FREQ, angle_to_compare(app->angle));
                                    break;
                                case Center:
                                    app->angle = app->angle_mid;
                                    custom_pwm_set_params(FREQ, angle_to_compare(app->angle));
                                    break;
                                case Sweep:
                                    app->angle = app->angle_min;
                                    // handled in ticks
                                    break;
                                default:
                                    break;
                                }
                            }
                        }
                    }
                    else if (input.type == InputTypePress || input.type == InputTypeRepeat)
                    {
                        // Edit mode: Up/Down/Left/Right handled by update_state
                        update_state(app, input.key, input.type);
                    }
                }
                else if (input.type == InputTypePress || input.type == InputTypeRepeat)
                {
                    update_state(app, input.key, input.type);

                    if (!app->running)
                    {
                        break;
                    }

                    switch (app->mode)
                    {
                    case Manual:
                        custom_pwm_set_params(FREQ, angle_to_compare(app->angle));
                        break;
                    case Center:
                        app->angle = app->angle_mid;
                        custom_pwm_set_params(FREQ, angle_to_compare(app->angle));
                        break;
                    case Sweep:
                        // handled in ticks
                        break;
                    case Momentary:
                        // entering Momentary: go to mid resting position
                        app->angle = app->angle_mid;
                        custom_pwm_set_params(FREQ, angle_to_compare(app->angle));
                        break;
                    }
                }
            }
        }
    }

    furi_timer_free(timer);
    app_free(app);

    return 0;
}
