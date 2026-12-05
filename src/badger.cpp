#include <stdio.h>
#include <string.h>

#include "pico/cyw43_arch.h"
#include "lwip/netif.h"
#include "pico/platform.h"
#include "pico/stdlib.h"
#include "hardware/pwm.h"
#include "hardware/sync.h"
#include "hardware/structs/ioqspi.h"
#include "hardware/structs/sio.h"
#include "hardware/rtc.h"

extern "C" {
#include "modules/http.h"
#include "modules/power.h"
#include "modules/app_runtime.h"
#include "modules/ntp_helper.h"
#include "modules/tiles.h"
#include "modules/tile_state.h"
}

#include "badger.h"
#include "startup_config.h"
#include "libraries/badger2040w/badger2040w.hpp"

using namespace pimoroni;

Badger2040W badger;

// BOOTSEL button detection function
// Must disable flash access while checking button state
bool __no_inline_not_in_flash_func(get_bootsel_button)() {
    const uint CS_PIN_INDEX = 1;

    // Must disable interrupts, as interrupt handlers may be in flash, and we
    // are about to temporarily disable flash access!
    uint32_t flags = save_and_disable_interrupts();

    // Set chip select to Hi-Z
    hw_write_masked(&ioqspi_hw->io[CS_PIN_INDEX].ctrl,
                    GPIO_OVERRIDE_LOW << IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB,
                    IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS);

    // Note we can't call into any sleep functions in flash right now
    for (volatile int i = 0; i < 1000; ++i);

    // The HI GPIO registers in SIO can observe and control the 6 QSPI pins.
    // Note the button pulls the pin *low* when pressed.
#if PICO_RP2040
    #define CS_BIT (1u << 1)
#else
    #define CS_BIT SIO_GPIO_HI_IN_QSPI_CSN_BITS
#endif
    bool button_state = !(sio_hw->gpio_hi_in & CS_BIT);

    // Need to restore the state of chip select, else we are going to have a
    // bad time when we return to code in flash!
    hw_write_masked(&ioqspi_hw->io[CS_PIN_INDEX].ctrl,
                    GPIO_OVERRIDE_NORMAL << IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB,
                    IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS);

    restore_interrupts(flags);

    return button_state;
}

int request_buttons[] = {badger.A, badger.B, badger.C};

static volatile bool halt_initiated = false;

static bool input_button_held();
static bool startup_button_led_tick(repeating_timer_t *);
static void deinit(const char *message);

int64_t halt_timeout_callback(alarm_id_t id, void *arg) {
    halt_initiated = true;
    return 0;
}

alarm_id_t rearm_halt_timeout(alarm_id_t id) {
    if (id != -1) {
        cancel_alarm(id);
    }
    halt_initiated = false;
    return add_alarm_in_ms(HALT_TIMEOUT_MS, halt_timeout_callback, NULL, false);
}


static bool wifi_initialised = false;
static volatile bool startup_input_capture = true;
static bool startup_time_sync_pending = false;
static bool wifi_connected_logged = false;
static uint32_t wifi_join_started = 0;
static uint8_t wifi_attempts = 0;

static void wifi_connect_async(bool hinted) {
    uint8_t bssid[6] = {255, 255, 255, 255, 255, 255};
    unsigned int bytes[6];
    if (hinted && WIFI_BSSID[0] && sscanf(WIFI_BSSID, "%x:%x:%x:%x:%x:%x",
            &bytes[0], &bytes[1], &bytes[2], &bytes[3], &bytes[4], &bytes[5]) == 6) {
        for (unsigned i = 0; i < 6; ++i) bssid[i] = bytes[i];
    }
    wifi_join_started = to_ms_since_boot(get_absolute_time());
    ++wifi_attempts;
    // A non-null BSSID (broadcast is allowed) is required for the channel hint
    // to reach the firmware's extended join path in this SDK.
    int result = hinted
        ? cyw43_wifi_join(&cyw43_state, strlen(WIFI_SSID), (const uint8_t *)WIFI_SSID,
              strlen(WIFI_PASSWORD), (const uint8_t *)WIFI_PASSWORD,
              CYW43_AUTH_WPA2_AES_PSK, bssid, WIFI_CHANNEL ? WIFI_CHANNEL : CYW43_CHANNEL_NONE)
        : cyw43_arch_wifi_connect_async(WIFI_SSID, WIFI_PASSWORD, CYW43_AUTH_WPA2_AES_PSK);
    DEBUG_PRINTF("startup: join submitted at %lu ms, attempt=%u hint=%d result=%d\n",
        (unsigned long)wifi_join_started, wifi_attempts, hinted, result);
}

bool wifi_up() {
    return wifi_initialised && cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA) == CYW43_LINK_UP;
}

bool wifi_format_ip(char *buffer, size_t size) {
    if (!wifi_up()) return false;
    cyw43_arch_lwip_begin();
    const ip4_addr_t *address = netif_ip4_addr(&cyw43_state.netif[CYW43_ITF_STA]);
    bool valid = !ip4_addr_isany_val(*address);
    if (valid) ip4addr_ntoa_r(address, buffer, size);
    cyw43_arch_lwip_end();
    return valid;
}

bool wifi_connection_failed() {
    if (!wifi_initialised || wifi_up()) return false;
    return cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA) == CYW43_LINK_BADAUTH ||
        (wifi_attempts >= WIFI_CONNECT_ATTEMPTS &&
         to_ms_since_boot(get_absolute_time()) - wifi_join_started >= WIFI_JOIN_TIMEOUT_MS);
}

static void wifi_service() {
    if (!wifi_initialised) return;
    uint32_t now = to_ms_since_boot(get_absolute_time());
    int status = cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA);
    if (status == CYW43_LINK_UP) {
        if (!wifi_connected_logged) {
            DEBUG_PRINTF("startup: IPv4 ready at %lu ms (join %lu ms)\n",
                (unsigned long)now, (unsigned long)(now - wifi_join_started));
            wifi_connected_logged = true;
        }
        return;
    }
    // Never restart an in-progress join every three seconds. Allow DHCP time
    // to finish too; stale channel/BSSID hints fall back to an unrestricted scan.
    bool timed_out = now - wifi_join_started >= WIFI_JOIN_TIMEOUT_MS;
    if (wifi_attempts < WIFI_CONNECT_ATTEMPTS && (timed_out || status < 0)) {
        if (status == CYW43_LINK_BADAUTH) return;
        wifi_connect_async(false);
    }
}

static void wifi_wait() {
    uint32_t start = to_ms_since_boot(get_absolute_time());
    while (!wifi_up()) {
        wifi_service();
        if (halt_initiated || (wifi_attempts >= WIFI_CONNECT_ATTEMPTS &&
            to_ms_since_boot(get_absolute_time()) - wifi_join_started >= WIFI_JOIN_TIMEOUT_MS) ||
            cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA) == CYW43_LINK_BADAUTH) {
            deinit("NO WIFI");
            continue;
        }
        badger.led(input_button_held() ? (startup_input_capture ? 255 : 0) :
            ((to_ms_since_boot(get_absolute_time()) / 100) % 2 ? 255 : 0));
        tight_loop_contents();
    }
    DEBUG_PRINTF("wifi_wait: %lu ms\n", (unsigned long)(to_ms_since_boot(get_absolute_time()) - start));
    badger.led(255);
}

static bool input_button_held() {
    const uint32_t mask = (1UL << badger.A) | (1UL << badger.B) | (1UL << badger.C) |
                          (1UL << badger.UP) | (1UL << badger.DOWN);
    return (gpio_get_all() & mask) != 0;
}

static bool startup_button_led_tick(repeating_timer_t *) {
    // Badger2040W::init() resets PWM and clears the LED before its blocking
    // display setup. Keep wake feedback lit through that reset, then remove
    // this temporary timer as soon as init returns.
    if (input_button_held()) pwm_set_gpio_level(badger.LED, 65535);
    return true;
}

static void http_activity_wait_led(bool service_requests = true) {
    if (input_button_held()) badger.led(startup_input_capture ? 255 : 0);
    wifi_service();
    if (startup_time_sync_pending && wifi_up()) {
        startup_time_sync_pending = false;
        ntp_helper_sync_time_async();
    }
    if (service_requests) app_service_network();
    uint32_t now = to_ms_since_boot(get_absolute_time());
    static uint32_t request_start_timer = 0;
    static uint32_t led_timer = 0;
    static bool led = true;

    // Press feedback takes priority; release restores the existing activity blink.
    if (input_button_held()) {
        badger.led(startup_input_capture ? 255 : 0);
        return;
    }
    if (halt_initiated || !app_is_initialised()) {
        led = false;
        badger.led(0);
        return;
    }

    // Association runs in the background, so show its progress even when
    // no user action is waiting for Wi-Fi and no HTTP requests are active.
    if (!wifi_up()) {
        request_start_timer = 0;
        led_timer = 0;
        led = true;
        badger.led((now / 100) % 2 ? 255 : 0);
        return;
    }

    if (http_active_request_count() == 0) {
        request_start_timer = 0;
        led_timer = 0;
        led = true;
        badger.led(255);
        return;
    }

    if (request_start_timer == 0) {
        request_start_timer = now;
        badger.led(255);
        return;
    }

    if ((now - request_start_timer) < 300) {
        badger.led(255);
        return;
    }

    if (led_timer == 0 || (now - led_timer) > 100) {
        badger.led(led ? 255 : 0);
        led = !led;
        led_timer = now;
    }
}

// GPIO edges remain available while the SDK synchronously brings up the radio.
// Capture arrow clicks there instead of trying to reconstruct them afterwards.
static volatile uint32_t startup_arrow_buttons = 0;
static volatile unsigned startup_arrow_clicks = 0;
static uint32_t startup_arrow_last_press[2] = {};
static bool startup_arrow_seen[2] = {};

static void button_gpio_callback(uint gpio, uint32_t events) {
    // Keep this IRQ path independent of the radio, renderer and floating point.
    // It acknowledges all five buttons even during blocking SDK/display work.
    if (gpio != badger.A && gpio != badger.B && gpio != badger.C &&
        gpio != badger.UP && gpio != badger.DOWN) return;
    pwm_set_gpio_level(badger.LED, input_button_held() == startup_input_capture ? 65535 : 0);
    if (!startup_input_capture || !(events & GPIO_IRQ_EDGE_RISE)) return;
    unsigned index = gpio == badger.UP ? 0 : 1;
    if (gpio != badger.UP && gpio != badger.DOWN) return;
    uint32_t now = to_ms_since_boot(get_absolute_time());
    if (startup_arrow_seen[index] && now - startup_arrow_last_press[index] < 80) return;
    startup_arrow_seen[index] = true;
    startup_arrow_last_press[index] = now;
    startup_arrow_buttons = 1UL << gpio;
    ++startup_arrow_clicks;
}

int wait_for_button_press_release(uint32_t initial_buttons = 0, unsigned initial_clicks = 1) {
    uint32_t mask = (1UL << badger.A) | (1UL << badger.B) | (1UL << badger.C) | (1UL << badger.UP) | (1UL << badger.DOWN);
    uint32_t sw_timer = to_ms_since_boot(get_absolute_time());
    int counter = 0;
    while (true) {
        // Wait for button press
        while(!(gpio_get_all() & mask) && !initial_buttons) {
            if (get_bootsel_button()) {
                return -1;
            }
            // timer callback has asked for a halt
            if (halt_initiated) {
                deinit(NULL);
            }
            // Allow a grace period before returning to record subsequent clicks
            if (counter > 0 && (to_ms_since_boot(get_absolute_time()) - sw_timer) > MULTI_CLICK_WAIT_MS) {
                return counter;
            }
            // Dispatch network work after the captured button event is handled.
            http_activity_wait_led(counter == 0);
        }
        sw_timer = to_ms_since_boot(get_absolute_time());
        if (initial_buttons) {
            counter += initial_clicks;
            badger.update_button_states(initial_buttons);
            initial_buttons = 0;
        } else {
            ++counter;
            badger.update_button_states();
        }
        badger.led(startup_input_capture ? 255 : 0);

        // Wait for button release
        while((gpio_get_all() & mask)) {
            http_activity_wait_led(false);
            tight_loop_contents();
        }

        badger.led(255);
        sleep_ms(80);    // debounce
    }
}

void tiles_init() {
    tiles_make_tiles();
    app_runtime_reset();
    app_set_initialised(true);
}

void init() {
    repeating_timer_t startup_led_timer;
    bool startup_led_timer_active = add_repeating_timer_ms(-1, startup_button_led_tick, NULL, &startup_led_timer);
    badger.init();
    if (startup_led_timer_active) cancel_repeating_timer(&startup_led_timer);
    badger.led(input_button_held() ? 255 : 0);

    adc_init();
    rtc_init();

    badger.graphics->set_font("bitmap8");
    badger.uc8151->set_update_speed(2);
    badger.graphics->set_thickness(2);

    badger.graphics->set_pen(15);
    badger.graphics->clear();

    // External RTC has 1 free byte, we can use this to store the current column and retrieve at reboot
    // This limits the max num of columns to 2^8 - 2, since 0 is being used here to signal that the RTC is not initialised
    tiles_init();
    uint8_t rtc_byte = badger.pcf85063a->get_byte();
    tiles_set_column((rtc_byte - 1 >= 0) ? rtc_byte - 1: 0);

    if (cyw43_arch_init()) {
        DEBUG_PRINTF("failed to initialise\n");
        deinit("NO WIFI");
    }
    wifi_initialised = true;
    DEBUG_PRINTF("startup: arch ready at %lu ms\n", (unsigned long)to_ms_since_boot(get_absolute_time()));
    cyw43_arch_enable_sta_mode();
    DEBUG_PRINTF("startup: station ready at %lu ms\n", (unsigned long)to_ms_since_boot(get_absolute_time()));
#if WIFI_NO_POWERSAVE
    cyw43_wifi_pm(&cyw43_state, CYW43_NONE_PM);
#endif
    wifi_connect_async(WIFI_CHANNEL != 0 || WIFI_BSSID[0] != '\0');

    // Scheduled wakes synchronise time and visible metrics before sleeping.
    if (badger.pressed_to_wake(badger.RTC)) {
        // Must wait for WiFi to be up before triggering an NTP request
        wifi_wait();
        // Retrieve time from NTP, falling back to the external RTC.
        ntp_helper_sync_time();
        // Refresh after the clock is valid so the render shows the correct time.
        app_refresh_visible_tiles(true);

        while (app_is_refresh_pending()) {
            tight_loop_contents();
        }
        deinit(NULL);
        
        // Set the external RTC free byte so we can later determine if it has been initalized
        badger.pcf85063a->set_byte(1);
    } else {
        // A missing or invalid clock must not turn a button wake into a
        // blocking Wi-Fi/NTP startup. Synchronise later from the idle loop.
        bool clock_valid = ntp_helper_restore_time();
        startup_time_sync_pending = !rtc_byte || !clock_valid;
        if (!rtc_byte) {
            badger.pcf85063a->set_byte(tiles_get_column() + 1);
        }
        // Refresh the current screen once connected, after the wake action
        // has been handled. Navigation may replace this with its own refresh.
        app_refresh_when_connected();
    }
    DEBUG_PRINTF("startup: controls ready at %lu ms\n", (unsigned long)to_ms_since_boot(get_absolute_time()));
    
}

void deinit(const char *message) {
    // Try again later if we are charging, because calling halt now would keep us awake
    if (power_is_charging()) {
        DEBUG_PRINTF("Cannot deinit whilst charging, rearming halt timeout instead of sleeping\n");
        rearm_halt_timeout(-1);
        return;
    }

    DEBUG_PRINTF("Going to sleep zZzZ\n");

    // The RTC wake path already refreshed the tiles once during init(), so avoid a second
    // visible refresh here when we're just going straight back to sleep.
    if (!badger.pressed_to_wake(badger.RTC)) {
        // Return to tiles screen, update status(s) and render to e-ink one last time before going to sleep
        app_set_current_screen(APP_SCREEN_TILES);
        app_set_active_tile(NULL);
        // Sleep must not initiate Wi-Fi waits or a new metrics batch.
        // Keep the retained display if this wake never changed it.
        while(app_is_refresh_pending()) {
            tight_loop_contents();
        }
        if (app_has_rendered() || message) app_render_current_screen(message, true, false);
    }
    app_set_initialised(false);
    if (wifi_initialised) cyw43_arch_deinit();
    wifi_initialised = false;
    tiles_free();
    ntp_helper_rearm_rtc_timer();
    badger.led(0);
    badger.halt();
}


static void render_initial_screen(uint32_t initial_buttons, unsigned initial_clicks) {
    // Finish the wake click sequence before drawing any page. Network work
    // stays deferred inside the input collector while clicks are accumulating.
    if (initial_buttons) {
        int clicks = wait_for_button_press_release(initial_buttons, initial_clicks);
        if (clicks > 0) {
            if (badger.pressed(badger.UP)) tiles_previous_column(clicks);
            else if (badger.pressed(badger.DOWN)) tiles_next_column(clicks);
            badger.pcf85063a->set_byte(tiles_get_column() + 1);
        }
    }
    // Power/status drawing is safe now that radio initialisation is complete.
    app_render_current_screen(NULL, false, false);
}


int main() {
    // Latch power immediately, then start the SDK async connection on every boot.

    // Latch battery power before any stdio setup.
    // Badger 2040W only recieves power from battery when a button / rtc / 3v3 pin are high, 
    //so we must set the 3v3 pin as soon as possible to latch power on after a button press
    gpio_set_function(badger.ENABLE_3V3, GPIO_FUNC_SIO);
    gpio_set_dir(badger.ENABLE_3V3, GPIO_OUT);
    gpio_put(badger.ENABLE_3V3, 1);
    // Immediate wake acknowledgement, before PWM, inputs, stdio, display or Wi-Fi.
    gpio_put(badger.LED, 1);
    gpio_set_dir(badger.LED, GPIO_OUT);
    gpio_set_function(badger.LED, GPIO_FUNC_SIO);

    pwm_config cfg = pwm_get_default_config();
    pwm_set_wrap(pwm_gpio_to_slice_num(badger.LED), 65535);
    pwm_init(pwm_gpio_to_slice_num(badger.LED), &cfg, true);
    pwm_set_gpio_level(badger.LED, 65535);
    gpio_set_function(badger.LED, GPIO_FUNC_PWM);
    // Arm capture before stdio, display setup, and radio firmware loading.
    const int input_buttons[] = {badger.A, badger.B, badger.C, badger.UP, badger.DOWN};
    for (int button : input_buttons) {
        gpio_set_function(button, GPIO_FUNC_SIO);
        gpio_set_dir(button, GPIO_IN);
        gpio_set_pulls(button, false, true);
    }
    startup_arrow_buttons = gpio_get_all() & ((1UL << badger.UP) | (1UL << badger.DOWN));
    if (startup_arrow_buttons) {
        startup_arrow_clicks = 1;
        uint32_t now = to_ms_since_boot(get_absolute_time());
        for (unsigned i = 0; i < 2; ++i) {
            int button = i == 0 ? badger.UP : badger.DOWN;
            if (startup_arrow_buttons & (1UL << button)) {
                startup_arrow_seen[i] = true;
                startup_arrow_last_press[i] = now;
            }
        }
    }
    pwm_set_gpio_level(badger.LED, input_button_held() ? 65535 : 0);
    gpio_set_irq_enabled_with_callback(badger.UP, GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL, true, button_gpio_callback);
    for (int button : input_buttons) {
        gpio_set_irq_enabled(button, GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL, true);
    }
    stdio_init_all();
    gpio_set_function(badger.RTC, GPIO_FUNC_SIO);
    gpio_set_dir(badger.RTC, GPIO_IN);
    gpio_set_pulls(badger.RTC, false, true);
    // Start the asynchronous join on every boot, before waiting for input.
    init();
    // A/B/C only wake the device. Consume a still-held wake press so it
    // cannot become a tile action; arrow capture continues in the meantime.
    uint32_t wake_only_buttons = (1UL << badger.A) | (1UL << badger.B) | (1UL << badger.C);
    while (gpio_get_all() & wake_only_buttons) {
        http_activity_wait_led(false);
        tight_loop_contents();
    }
    uint32_t irq_state = save_and_disable_interrupts();
    // Keep edge feedback active; only stop accumulating startup clicks.
    startup_input_capture = false;
    uint32_t initial_buttons = startup_arrow_buttons;
    unsigned initial_clicks = startup_arrow_clicks;
    restore_interrupts(irq_state);

    render_initial_screen(initial_buttons, initial_clicks);

    alarm_id_t halt_timeout_id = -1;
    while(true) {
        halt_timeout_id = rearm_halt_timeout(halt_timeout_id);
        

        // Wait for button press
        int click_count = wait_for_button_press_release();

        // Check BOOTSEL button
        if (click_count == -1) {
            badger.led(0);
            uint32_t pressed_at = to_ms_since_boot(get_absolute_time());
            while (get_bootsel_button()) {
                http_activity_wait_led(false);
                sleep_ms(10);
            }
            bool long_press = to_ms_since_boot(get_absolute_time()) - pressed_at >= 1500;
            badger.led(255);
            if (long_press) {
                app_render_current_screen(NULL, false, true);
            } else {
                app_refresh_current_screen();
            }
            continue;
        }

        if (app_is_refresh_pending()) {
            continue;
        }

        char tiles_base_idx = tiles_get_base_idx();

        if (app_get_current_screen() == APP_SCREEN_TILES) {
            if (badger.pressed(badger.UP) || badger.pressed(badger.DOWN)) {
                if (badger.pressed(badger.UP)) {
                    tiles_previous_column(click_count);
                } else {
                    tiles_next_column(click_count);
                }
                badger.pcf85063a->set_byte(tiles_get_column() + 1);
                app_refresh_visible_tiles(true);
                continue;
            }

            TILE *tile = NULL;
            for (uint i = 0; i < count_of(request_buttons); i++) {
                if (!badger.pressed(request_buttons[i])) {
                    continue;
                }
                if (tile_array && tiles_idx_in_bounds(tiles_base_idx + i)) {
                    tile = tile_array->tiles[tiles_base_idx + i];
                }
            }

            if (!tile) {
                continue;
            }

            app_set_active_tile(tile);
            
            // For RESTFUL tiles, just trigger the action/status callback chain
            if (tile->type == TILE_TYPE_RESTFUL) {
                app_request_restful_action(tile);
                continue;
            }
            
            app_set_current_screen(APP_SCREEN_DETAIL);
            // Detail data is an explicit user request.
            app_refresh_tile_detail(app_get_active_tile());
            continue;
        }

        if (app_get_current_screen() == APP_SCREEN_DETAIL && app_get_active_tile()) {
            if (badger.pressed(badger.UP)) {
                app_restore_tiles_screen(true);
                continue;
            }
            if (badger.pressed(badger.DOWN)) {
                app_refresh_tile_detail(app_get_active_tile());
                continue;
            }
            if (badger.pressed(badger.A)) {
                if (app_get_active_tile()->type == TILE_TYPE_RADIATOR) {
                    app_request_tile_boost_edit(app_get_active_tile());
                } else {
                    if (app_get_active_tile()->schedule_request) {
                        app_request_tile_schedule_edit(app_get_active_tile());
                    }
                }
                continue;
            }
            if (badger.pressed(badger.B)) {
                if (app_get_active_tile()->type == TILE_TYPE_BOILER) {
                    app_request_boiler_target_toggle(app_get_active_tile());
                } else if (app_get_active_tile()->type == TILE_TYPE_RADIATOR) {
                    app_request_tile_schedule_edit(app_get_active_tile());
                }
                continue;
            }
        }

        if (app_get_current_screen() == APP_SCREEN_BOOST && app_get_active_tile()) {
            if (badger.pressed(badger.UP)) {
                app_set_current_screen(APP_SCREEN_DETAIL);
                app_refresh_tile_detail(app_get_active_tile());
                continue;
            }
            if (badger.pressed(badger.B)) {
                tile_set_boost_value(app_get_active_tile(), tile_get_boost_value(app_get_active_tile()) + click_count);
                app_render_current_screen(NULL, false, false);
                continue;
            }
            if (badger.pressed(badger.C)) {
                tile_set_boost_value(app_get_active_tile(), tile_get_boost_value(app_get_active_tile()) - click_count);
                app_render_current_screen(NULL, false, false);
                continue;
            }
            if (badger.pressed(badger.A)) {
                app_request_tile_boost_submit(app_get_active_tile());
                continue;
            }
        }

        if (app_get_current_screen() == APP_SCREEN_SCHEDULE && app_get_active_tile()) {
            if (badger.pressed(badger.UP)) {
                app_set_current_screen(APP_SCREEN_DETAIL);
                app_refresh_tile_detail(app_get_active_tile());
                continue;
            }
            if (badger.pressed(badger.B)) {
                int idx = tile_get_schedule_index(app_get_active_tile()) + click_count;
                tile_set_schedule_index(app_get_active_tile(), idx);
                app_render_current_screen(NULL, false, false);
                continue;
            }
            if (badger.pressed(badger.C)) {
                // decrement schedule index by click_count
                int idx = tile_get_schedule_index(app_get_active_tile()) - click_count;
                tile_set_schedule_index(app_get_active_tile(), idx);
                app_render_current_screen(NULL, false, false);
                continue;
            }
            if (badger.pressed(badger.A)) {
                app_request_tile_schedule_submit(app_get_active_tile());
                continue;
            }
        }

    }
    return 0;
}
