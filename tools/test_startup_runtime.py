#!/usr/bin/env python3
"""Host regression checks with mocked hardware and the ARM target's unsigned char."""

from pathlib import Path
import tempfile,subprocess
root=Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as tmp:
 p=Path(tmp)
 files={
 'lwip/err.h':'#pragma once\ntypedef int err_t;\n',
 'badger.h':'#pragma once\n#define DEBUG_PRINTF(...) ((void)0)\n#define count_of(x) (sizeof(x)/sizeof((x)[0]))\nbool wifi_up();\nbool wifi_connection_failed();\n',
 'libraries/badger2040w/badger2040w.hpp':'''#pragma once
namespace pimoroni {
struct Graphics { void set_pen(int) {} void clear() {} };
struct Display { unsigned waits=0;void busy_wait() { ++waits; } };
struct Badger2040W { Graphics g; Display d; Graphics *graphics=&g; Display *uc8151=&d; void update() {} };
}
''',
 'modules/screens.h':'''#pragma once
#include "libraries/badger2040w/badger2040w.hpp"
#include "modules/tiles.h"
void draw_tile_detail(pimoroni::Badger2040W&, TILE*);
void draw_tile_boost(pimoroni::Badger2040W&, TILE*);
void draw_tile_schedule(pimoroni::Badger2040W&, TILE*);
void draw_tiles(pimoroni::Badger2040W&, const char*, const char*);
void draw_status_bar(pimoroni::Badger2040W&, const char*, bool, bool);
''',
 'test.cpp':r'''
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "modules/app_runtime.h"
#include "modules/tile_state.h"
#include "modules/screens.h"
pimoroni::Badger2040W badger;
bool connected=false;
bool connection_failed=false;
unsigned active_requests=0, draws=0;
std::vector<int> submitted;
std::vector<TILE*> requested;
bool wifi_up() { return connected; }
bool wifi_connection_failed() { return connection_failed; }
TILES *tile_array=nullptr;
char tiles_get_base_idx() { return 0; }
char tiles_idx_in_bounds(char idx) { return tile_array && idx < tile_array->used; }
uint8_t http_active_request_count() { return active_requests; }
void draw_tile_detail(pimoroni::Badger2040W&,TILE*) { ++draws; }
void draw_tile_boost(pimoroni::Badger2040W&,TILE*) { ++draws; }
void draw_tile_schedule(pimoroni::Badger2040W&,TILE*) { ++draws; }
void draw_tiles(pimoroni::Badger2040W&,const char*,const char*) { ++draws; }
void draw_status_bar(pimoroni::Badger2040W&,const char*,bool,bool) {}
RESTFUL_REQUEST *restful_make_request(void *tile,const char*,RESTFUL_REQUEST_DATA *action,
 RESTFUL_REQUEST_DATA *status,RESTFUL_REQUEST_DATA *battery,int value,http_callback_t cb) {
 auto *r=(RESTFUL_REQUEST*)calloc(1,sizeof(RESTFUL_REQUEST));
 r->tile=tile;r->template_value=value;r->action_request=action;r->status_request=status;r->battery_request=battery;r->callback=cb;
 return r;
}
void restful_request(RESTFUL_REQUEST *r) {
 if (r->action_request && r->action_request->json_body && strstr(r->action_request->json_body,"schedule")) {
  assert(strcmp(r->action_request->endpoint,"/v2/radiator/office")==0);
  assert(strcmp(r->action_request->json_body,"{\"code\":\"schedule\",\"value\":\"office\"}")==0);
  assert(r->status_request==((TILE*)r->tile)->schedule_status_request);
  assert(r->battery_request==((TILE*)r->tile)->status_request);
  free(r->action_request->method);free(r->action_request->endpoint);free(r->action_request->json_body);free(r->action_request);
 }
 assert(connected); requested.push_back((TILE*)r->tile);submitted.push_back(r->template_value);free(r);
}
bool restful_request_continue(RESTFUL_REQUEST*) { return false; }
void restful_free_request(RESTFUL_REQUEST *r) { free(r); }
void restful_free_request_data(RESTFUL_REQUEST_DATA *r) { free(r); }
RESTFUL_REQUEST_DATA *restful_make_request_data(char *method,char *endpoint,char *body) {
 auto *r=(RESTFUL_REQUEST_DATA*)calloc(1,sizeof(RESTFUL_REQUEST_DATA));r->method=method;r->endpoint=endpoint;r->json_body=body;return r;
}
int main() {
 RESTFUL_REQUEST_DATA req={};TILE radiator={},rest={},boiler={};
 radiator.type=TILE_TYPE_RADIATOR;radiator.boost_request=&req;radiator.status_request=&req;
 rest.type=TILE_TYPE_RESTFUL;rest.action_request=&req;
 boiler.type=TILE_TYPE_BOILER;boiler.target_request=&req;boiler.target_temp=50;
 TILE *items[]={&radiator};TILES tiles={(char*)"test",items,1,1};tile_array=&tiles;
 app_runtime_reset();app_set_initialised(true);
 app_refresh_visible_tiles(true);
 assert(draws==1 && submitted.empty() && !app_is_refresh_pending());
 app_set_active_tile(&radiator);app_set_current_screen(APP_SCREEN_DETAIL);
 app_refresh_tile_detail(&radiator);
 assert(draws==2 && submitted.empty());
 app_request_tile_boost_edit(&radiator);
 assert(app_get_current_screen()==APP_SCREEN_BOOST && submitted.empty());
 tile_set_boost_value(&radiator,7);app_request_tile_boost_submit(&radiator);
 assert(app_get_current_screen()==APP_SCREEN_DETAIL && submitted.empty());
 tile_set_boost_value(&radiator,99);
 app_request_restful_action(&rest);app_request_boiler_target_toggle(&boiler);
 app_service_network();assert(submitted.empty());
 connected=true;active_requests=1;app_service_network();assert(submitted.empty());
 active_requests=0;app_service_network();assert(submitted.size()==1 && submitted[0]==7);
 app_service_network();assert(submitted.size()==2 && requested[1]==&rest);
 app_service_network();assert(submitted.size()==3 && submitted[2]==350);
 app_service_network();assert(submitted.size()==4 && requested[3]==&radiator);
 app_service_network();assert(submitted.size()==4);
 // Reset cancels deferred work; reconnecting must not trigger an unrequested refresh.
 connected=false;app_request_restful_action(&rest);app_runtime_reset();connected=true;
 app_service_network();assert(submitted.size()==4);
 // Navigation updates the pending read to the current screen, including return to tiles.
 connected=false;app_set_active_tile(&radiator);app_set_current_screen(APP_SCREEN_DETAIL);
 app_refresh_tile_detail(&radiator);app_restore_tiles_screen(true);
 assert(app_get_current_screen()==APP_SCREEN_TILES && !app_is_refresh_pending());
 connected=true;app_service_network();assert(submitted.size()==5 && requested.back()==&radiator);
 // Exhausted connection attempts fail queued work without blocking control.
 app_runtime_reset();connected=false;app_request_restful_action(&rest);
 connection_failed=true;app_service_network();connected=true;app_service_network();
 assert(submitted.size()==5);
 // Startup refresh stays idle until connection and is submitted only once.
 app_runtime_reset();connected=false;connection_failed=false;
 size_t before=submitted.size();unsigned before_draws=draws;
 app_refresh_when_connected();app_service_network();
 assert(submitted.size()==before && draws==before_draws);
 connected=true;app_service_network();assert(submitted.size()==before+1);
 app_service_network();assert(submitted.size()==before+1);
 // Automatic reads must not interrupt an edit screen.
 app_runtime_reset();connected=false;app_refresh_when_connected();
 app_set_active_tile(&radiator);app_request_tile_boost_edit(&radiator);
 connected=true;before=submitted.size();app_service_network();assert(submitted.size()==before);
 app_set_current_screen(APP_SCREEN_DETAIL);app_service_network();assert(submitted.size()==before+1);
 // Radiator scheduling uses its own endpoint and preserves the offline selection.
 app_runtime_reset();
 RESTFUL_REQUEST_DATA schedule_req={(char*)"POST",(char*)"/v2/radiator/office",(char*)"{\"code\":\"schedule\",\"value\":\"%s\"}"};
 char *schedules[]={(char*)"default",(char*)"office"};
 radiator.schedule_request=&schedule_req;radiator.schedule_status_request=&req;
 radiator.schedules=schedules;radiator.schedule_count=2;
 tile_set_string_field(&radiator.schedule_status_value,"office");
 app_request_tile_schedule_edit(&radiator);
 assert(app_get_current_screen()==APP_SCREEN_SCHEDULE && tile_get_schedule_index(&radiator)==1);
 before=submitted.size();app_request_tile_schedule_submit(&radiator);
 assert(submitted.size()==before+1 && requested.back()==&radiator);
 connected=false;app_request_tile_schedule_submit(&radiator);
 tile_set_schedule_index(&radiator,0);
 connected=true;app_service_network();
 assert(submitted.size()==before+2 && tile_get_schedule_index(&radiator)==1);
 puts("PASS: offline navigation/editing, action values/order, HTTP gating, deferred reads, reset cancellation");
}
'''
 }
 for name,text in files.items():
  dest=p/name;dest.parent.mkdir(parents=True,exist_ok=True);dest.write_text(text)
 subprocess.run(['g++','-std=c++17','-funsigned-char','-include','stdio.h','-DDEBUG_PRINT=0','-I'+str(p),'-I'+str(root/'src'),str(p/'test.cpp'),str(root/'src/modules/app_runtime.cpp'),str(root/'src/modules/tile_state.c'),'-o',str(p/'test')],check=True)
 subprocess.run([str(p/'test')],check=True)

 # Exercise the production input loop with a press already released during startup.
 source=(root/'src/badger.cpp').read_text()
 input_loop=source[source.index('static volatile uint32_t startup_arrow_buttons'):source.index('\nvoid tiles_init()')]
 wake_test=r'''#include <cassert>
#include <cstdint>
#include <cstddef>
#define MULTI_CLICK_WAIT_MS 350
#define GPIO_IRQ_EDGE_RISE 8
#define GPIO_IRQ_EDGE_FALL 4
using uint = unsigned;
static uint32_t now=0;
static bool second_click=false;
static bool expect_initial=true;
bool startup_input_capture=true;
static uint32_t held_override=0;
static unsigned led_level=0;
struct Badger {
 int A=0,B=1,C=2,UP=3,DOWN=4,LED=5;uint32_t state=0;
 void update_button_states(uint32_t value=0) { state=value ? value : (1UL<<UP); }
 void led(int) {}
} badger;
bool halt_initiated=false;
uint32_t gpio_get_all() { if(held_override) return held_override;return second_click && now>=100 && now<140 ? 1UL<<badger.UP : 0; }
bool input_button_held() { return gpio_get_all()!=0; }
void pwm_set_gpio_level(unsigned,unsigned value) { led_level=value; }
uint32_t get_absolute_time() { return now; }
uint32_t to_ms_since_boot(uint32_t value) { return value; }
bool get_bootsel_button() { return false; }
void deinit(const char*) { assert(false); }
void http_activity_wait_led(bool service=true) { assert(!service || !expect_initial); now+=20; }
void tight_loop_contents() { ++now; }
void sleep_ms(unsigned ms) { now+=ms; }
'''
 wake_test+=input_loop+r'''
int main() {
 assert(wait_for_button_press_release(1UL<<badger.UP)==1);
 assert(badger.state==(1UL<<badger.UP));
 now=0;second_click=true;
 assert(wait_for_button_press_release(1UL<<badger.UP)==2);
 assert(badger.state==(1UL<<badger.UP));
 // Clicks during firmware load, including debounce, survive as a complete burst.
 now=0;second_click=false;
 button_gpio_callback(badger.UP,GPIO_IRQ_EDGE_RISE);
 now=20;button_gpio_callback(badger.UP,GPIO_IRQ_EDGE_RISE);
 now=120;button_gpio_callback(badger.UP,GPIO_IRQ_EDGE_RISE);
 now=240;button_gpio_callback(badger.UP,GPIO_IRQ_EDGE_RISE);
 assert(startup_arrow_clicks==3);
 assert(wait_for_button_press_release(startup_arrow_buttons,startup_arrow_clicks)==3);
 assert(badger.state==(1UL<<badger.UP));
 // DOWN has identical capture/count behaviour.
 startup_arrow_clicks=0;startup_arrow_buttons=0;
 now=1000;button_gpio_callback(badger.DOWN,GPIO_IRQ_EDGE_RISE);
 now=1120;button_gpio_callback(badger.DOWN,GPIO_IRQ_EDGE_RISE);
 assert(wait_for_button_press_release(startup_arrow_buttons,startup_arrow_clicks)==2);
 assert(badger.state==(1UL<<badger.DOWN));
 // A/B/C do not seed an initial action. A later deliberate arrow still works.
 startup_arrow_clicks=0;startup_arrow_buttons=0;
 button_gpio_callback(badger.A,GPIO_IRQ_EDGE_RISE);
 button_gpio_callback(badger.B,GPIO_IRQ_EDGE_RISE);
 button_gpio_callback(badger.C,GPIO_IRQ_EDGE_RISE);
 assert(startup_arrow_clicks==0 && startup_arrow_buttons==0);
 now=0;second_click=true;expect_initial=false;
 assert(wait_for_button_press_release(startup_arrow_buttons,startup_arrow_clicks)==1);
 assert(badger.state==(1UL<<badger.UP));
 // LED feedback survives startup capture being disabled, for every button.
 startup_input_capture=false;second_click=false;
 unsigned saved_clicks=startup_arrow_clicks;
 for(int button=0;button<5;++button) {
  held_override=1UL<<button;button_gpio_callback(button,GPIO_IRQ_EDGE_RISE);
  assert(led_level==0);
  held_override=0;button_gpio_callback(button,GPIO_IRQ_EDGE_FALL);
  assert(led_level==65535 && startup_arrow_clicks==saved_clicks);
 }
}
'''
 (p/'wake.cpp').write_text(wake_test)
 subprocess.run(['g++','-std=c++17','-funsigned-char',str(p/'wake.cpp'),'-o',str(p/'wake')],check=True)
 subprocess.run([str(p/'wake')],check=True)
 print('PASS: initial UP/DOWN multi-click capture, debounce, A/B/C wake-only, subsequent normal input')
 # Check the production status bar's connection-dependent text on every render.
 screens=(root/'src/modules/screens.cpp').read_text()
 status_function=screens[screens.index('void draw_status_bar('):screens.index('\nvoid draw_tiles(')]
 status_test=r'''#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#define WIDTH 296
#define HEIGHT 128
bool connected=false,valid_clock=true;
bool wifi_format_ip(char *buffer,size_t size) {
 if (!connected) return false;
 snprintf(buffer,size,"192.168.100.123");return true;
}
unsigned clock_reads=0;
bool wifi_up() { return connected; }
struct datetime_t { int hour=0,min=0; };
bool rtc_get_datetime(datetime_t *dt) { ++clock_reads;dt->hour=14;dt->min=35;return valid_clock; }
bool power_is_charging() { return true; }
void power_voltage(float *v) { *v=4; }
int power_percent(float*) { return 100; }
uint8_t image_icon_wifi_on[1],image_icon_wifi_off[1],image_status_battery_charging[1],image_status_battery_discharging[1],image_status_sleeping[1];
const int image_status_size=16;
struct Heading { const char *heading="UP"; uint8_t *icon=nullptr; } heading;
Heading *tiles_get_heading() { return &heading; }
struct Rect { Rect(int,int,int,int) {} };
struct Point { int x,y;Point(int a,int b):x(a),y(b) {} };
namespace pimoroni {
struct Graphics {
 std::vector<std::string> texts;
 int first_x=0;float first_scale=0;
 int measure_text(const char *s,float scale) { return strlen(s)*6*scale; }
 void set_pen(int) {} void rectangle(Rect) {}
 void text(const char *s,Point pos,int,float scale) { if(texts.empty()) {first_x=pos.x;first_scale=scale;} texts.emplace_back(s); }
};
struct Badger2040W { Graphics g;Graphics *graphics=&g;void image(uint8_t*,Rect) {} };
}
'''
 status_test+=status_function+r'''
int main() {
 pimoroni::Badger2040W b;
 uint8_t icon[1];heading.icon=icon;
 draw_status_bar(b,nullptr,false,false);
 assert(b.g.texts.front()=="RADIANT BADGER" && clock_reads==0);
 assert(b.g.texts.size()==1 && b.g.first_scale==2.0f && b.g.first_x==64);
 connected=true;b.g.texts.clear();draw_status_bar(b,nullptr,false,false);
 assert(b.g.texts.front()=="14:35" && clock_reads==1);
 assert(b.g.texts.size()==2 && b.g.texts[1]=="UP");
 connected=false;b.g.texts.clear();draw_status_bar(b,nullptr,false,false);
 assert(b.g.texts.front()=="RADIANT BADGER" && clock_reads==1);
 b.g.texts.clear();draw_status_bar(b,"NO WIFI",false,false);
 assert(b.g.texts.front()=="NO WIFI" && clock_reads==1);
 connected=true;valid_clock=false;b.g.texts.clear();draw_status_bar(b,nullptr,false,false);
 assert(b.g.texts.front()=="--:--");
 b.g.texts.clear();draw_status_bar(b,nullptr,false,true);
 assert(b.g.texts.front()=="192.168.100.123" && b.g.first_scale==1.0f);
 b.g.texts.clear();draw_status_bar(b,"ERROR",false,true);assert(b.g.texts.front()=="ERROR");
 connected=false;b.g.texts.clear();draw_status_bar(b,nullptr,false,true);assert(b.g.texts.front()=="NO IP");
 connected=true;valid_clock=true;
 b.g.texts.clear();draw_status_bar(b,nullptr,false,false);assert(b.g.texts.front()=="14:35");
}
'''
 (p/'status.cpp').write_text(status_test)
 subprocess.run(['g++','-std=c++17','-funsigned-char',str(p/'status.cpp'),'-o',str(p/'status')],check=True)
 subprocess.run([str(p/'status')],check=True)
 print('PASS: offline branding, connected clock, disconnect, explicit messages, invalid clock')
 # Run the production init flow with the power GPIO dependency enforced.
 init_function=source[source.index('void init() {'):source.index('\nvoid deinit(const char *message) {')]
 init_test=r'''#include <cassert>
#include <cstdint>
#include <cstddef>
#define DEBUG_PRINTF(...) ((void)0)
#define WIFI_NO_POWERSAVE 1
#define WIFI_CHANNEL 11
#define WIFI_BSSID "aa:bb:cc:dd:ee:ff"
#define CYW43_NONE_PM 0
int cyw43_state=0;
bool wifi_initialised=false,startup_time_sync_pending=false;
bool rtc_wake=false,join_submitted=false;
unsigned renders=0,sleeps=0,ntp_syncs=0;
int column=0,first_render_column=-1;
bool down_pressed=true;
struct Graphics { void set_font(const char*) {} void set_thickness(int) {} void set_pen(int) {} void clear() {} };
struct Panel { void set_update_speed(int) {} };
struct MockRTC { uint8_t byte=1; uint8_t get_byte() { return byte; } void set_byte(uint8_t b) { byte=b; } };
struct Badger { Graphics g;Panel p;MockRTC r;Graphics *graphics=&g;Panel *uc8151=&p;MockRTC *pcf85063a=&r;
 int RTC=5,UP=3,DOWN=4;bool pressed(int button) { return down_pressed ? button==DOWN : button==UP; } void init() {} void led(int) {} bool pressed_to_wake(int) { return rtc_wake; }
} badger;
struct repeating_timer_t {};
bool startup_button_led_tick(repeating_timer_t*) {return true;}
bool add_repeating_timer_ms(int,bool(*)(repeating_timer_t*),void*,repeating_timer_t*) {return true;}
bool cancel_repeating_timer(repeating_timer_t*) {return true;}
bool input_button_held() { return false; }
void adc_init() {} void rtc_init() {} void tiles_init() {} void tiles_set_column(int c) { column=c; } int tiles_get_column() { return column; }
void tiles_previous_column(int c) { column=(column-c+5)%5; }
void tiles_next_column(int c) { column=(column+c)%5; }
int wait_for_button_press_release(uint32_t,unsigned count) { return count; }
int cyw43_arch_init() { assert(cyw43_state==0);cyw43_state=1;return 0; }
void cyw43_arch_enable_sta_mode() { assert(cyw43_state==1);cyw43_state=2; }
void cyw43_wifi_pm(int*,int) { assert(cyw43_state==2); }
void wifi_connect_async(bool) { assert(cyw43_state==2);join_submitted=true; }
// Reading VBUS before arch init is the startup regression we must catch.
bool power_is_charging() { assert(cyw43_state>=1);return true; }
void app_render_current_screen(const char*,bool,bool) { power_is_charging();assert(join_submitted);if(!renders) first_render_column=column;++renders; }
bool ntp_helper_restore_time() { return true; }
void wifi_wait() { assert(join_submitted); }
void ntp_helper_sync_time() { ++ntp_syncs; }
void app_refresh_visible_tiles(bool) { app_render_current_screen(nullptr,false,false); }
bool app_is_refresh_pending() { return false; }
void app_refresh_when_connected() {}
void tight_loop_contents() {}
void deinit(const char*) { ++sleeps;throw 1; }
'''
 startup_render=source[source.index('static void render_initial_screen('):source.index('\nint main() {')]
 init_test+=startup_render+init_function+r'''
int main() {
 init();assert(renders==0 && wifi_initialised && join_submitted && sleeps==0);
 render_initial_screen(1UL<<badger.DOWN,2);
 assert(renders==1 && first_render_column==2 && column==2 && badger.r.byte==3);
 renders=0;first_render_column=-1;column=0;down_pressed=false;
 render_initial_screen(1UL<<badger.UP,2);
 assert(renders==1 && first_render_column==3 && column==3);
 renders=0;first_render_column=-1;
 render_initial_screen(0,0);assert(renders==1 && first_render_column==3);
 cyw43_state=0;join_submitted=false;renders=0;rtc_wake=true;
 try { init();assert(false); } catch(int) {}
 assert(renders==1 && ntp_syncs==1 && sleeps==1);
}
'''
 (p/'init.cpp').write_text(init_test)
 subprocess.run(['g++','-std=c++17','-funsigned-char',str(p/'init.cpp'),'-o',str(p/'init')],check=True)
 subprocess.run([str(p/'init')],check=True)
 print('PASS: initial double UP/DOWN selects page before first render, wake-only render, RTC single refresh')
 # Validate held-button priority and resuming the existing Wi-Fi blink.
 led_function=source[source.index('static bool input_button_held() {'):source.index('// GPIO edges remain available')]
 led_test=r'''#include <cassert>
#include <cstdint>
struct repeating_timer_t {};
struct Badger { int A=0,B=1,C=2,UP=3,DOWN=4,LED=5;unsigned level=0;void led(unsigned v) {level=v;} } badger;
unsigned raw_pwm=0;
void pwm_set_gpio_level(unsigned,unsigned value) {raw_pwm=value;}
uint32_t buttons=0,now=0;
bool connected=false,halt_initiated=false,startup_time_sync_pending=false;
bool startup_input_capture=true;
uint32_t gpio_get_all() {return buttons;}
uint32_t get_absolute_time() {return now;}
uint32_t to_ms_since_boot(uint32_t t) {return t;}
bool wifi_up() {return connected;}
void wifi_service() {}
void ntp_helper_sync_time_async() {}
void app_service_network() {}
bool app_is_initialised() {return true;}
unsigned http_active_request_count() {return 0;}
'''
 led_test+=led_function+r'''
int main() {
 now=0;http_activity_wait_led();assert(badger.level==0);
 now=100;http_activity_wait_led();assert(badger.level==255);
 for(int button=0;button<5;++button) {
  buttons=1UL<<button;now=200;http_activity_wait_led(false);assert(badger.level==255);
  buttons=0;http_activity_wait_led(false);assert(badger.level==0);
  now=300;http_activity_wait_led(false);assert(badger.level==255);
 }
 startup_input_capture=false;
 for(int button=0;button<5;++button) {
  buttons=1UL<<button;http_activity_wait_led(false);assert(badger.level==0);
  buttons=0;connected=true;http_activity_wait_led(false);assert(badger.level==255);
 }
 connected=false;now=200;http_activity_wait_led(false);assert(badger.level==0);
 now=300;http_activity_wait_led(false);assert(badger.level==255);
 // The temporary startup timer restores PWM after the library clears it.
 buttons=1UL<<badger.A;raw_pwm=0;startup_button_led_tick(nullptr);assert(raw_pwm==65535);
 buttons=0;raw_pwm=0;startup_button_led_tick(nullptr);assert(raw_pwm==0);
}
'''
 (p/'led.cpp').write_text(led_test)
 subprocess.run(['g++','-std=c++17','-funsigned-char',str(p/'led.cpp'),'-o',str(p/'led')],check=True)
 subprocess.run([str(p/'led')],check=True)
 print('PASS: wake LED on, post-boot press off/release on, Wi-Fi blink retained')
