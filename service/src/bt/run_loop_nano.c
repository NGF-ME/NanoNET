/*
 * run_loop_nano.c — btstack run loop for the NanoNET net thread.
 *
 * Polls data sources, runs cross-thread callbacks (mutex-protected list),
 * processes timers, then sleeps 1 ms (or a little longer when idle for a
 * while). lwIP (NO_SYS) runs on the same thread via btstack timers.
 */
#include "btstack_config.h"
#include "btstack_run_loop.h"
#include "btstack_run_loop_base.h"
#include "btstack_linked_list.h"
#include "nano_os.h"

static nano_mutex_t s_cb_lock;
static btstack_linked_list_t s_callbacks;
static volatile bool s_exit, s_trigger;
static uint32_t s_idle_since;

static uint32_t rl_time_ms(void) { return nano_ms(); }

static void rl_set_timer(btstack_timer_source_t *ts, uint32_t ms) { ts->timeout = nano_ms() + ms; }

static void rl_init(void)
{
    btstack_run_loop_base_init();
    nano_mutex_init(&s_cb_lock);
    s_callbacks = NULL;
    s_exit = false;
}

static void rl_execute_on_main_thread(btstack_context_callback_registration_t *reg)
{
    nano_mutex_lock(&s_cb_lock);
    /* ignore duplicates (same registration queued twice) */
    btstack_linked_list_add_tail(&s_callbacks, (btstack_linked_item_t *)reg);  /* no-op if queued */
    nano_mutex_unlock(&s_cb_lock);
    s_trigger = true;
}

static void rl_poll_from_irq(void) { s_trigger = true; }

static bool run_callbacks(void)
{
    bool any = false;
    for (;;) {
        nano_mutex_lock(&s_cb_lock);
        btstack_context_callback_registration_t *reg =
            (btstack_context_callback_registration_t *)btstack_linked_list_pop(&s_callbacks);
        nano_mutex_unlock(&s_cb_lock);
        if (!reg) break;
        any = true;
        reg->callback(reg->context);
    }
    return any;
}

static void rl_execute(void)
{
    while (!s_exit) {
        btstack_run_loop_base_poll_data_sources();
        bool busy = run_callbacks();
        uint32_t now = nano_ms();
        btstack_run_loop_base_process_timers(now);
        if (busy || s_trigger) { s_trigger = false; s_idle_since = now; }
        /* Every wake-up costs the UI task a context switch, so poll gently:
           2 ms while data flows, 5 ms after 50 ms quiet, 10 ms after 2 s.
           The UART RX ring holds 64 KB (~0.2 s at full speed), and a 2 ms tick
           drains it far faster than the BNEP link can fill it. */
        uint32_t idle = now - s_idle_since;
        nano_sleep_ms(idle > 2000 ? 10 : idle > 50 ? 5 : 2);
    }
}

void run_loop_nano_mark_busy(void) { s_trigger = true; }

static void rl_trigger_exit(void) { s_exit = true; }

static const btstack_run_loop_t s_rl = {
    rl_init,
    btstack_run_loop_base_add_data_source,
    btstack_run_loop_base_remove_data_source,
    btstack_run_loop_base_enable_data_source_callbacks,
    btstack_run_loop_base_disable_data_source_callbacks,
    rl_set_timer,
    btstack_run_loop_base_add_timer,
    btstack_run_loop_base_remove_timer,
    rl_execute,
    btstack_run_loop_base_dump_timer,
    rl_time_ms,
    rl_poll_from_irq,
    rl_execute_on_main_thread,
    rl_trigger_exit,
};

const btstack_run_loop_t *btstack_run_loop_nano_get_instance(void) { return &s_rl; }
