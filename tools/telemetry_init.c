/* QEMU-only initramfs overlay. Never linked into the release /init. */
#include "audit.h"
#include "export.h"
#include <stdio.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <unistd.h>

static unsigned scenario, step;
void fixture_sample(struct telemetry_sample *s)
{
    s->ac = 1;
    s->battery_mw = 4500;
    s->battery_mv = 12000;
    s->adapter_mw = 40000;
    s->fan = 2200;
    s->temp = s->phase == IDLE ? 41000 : s->phase == COOL ? 51000 : 71000;
    s->package_event = s->core_event = 0;
    if (scenario == 3 && s->phase == RAMP) s->temp = NO_VALUE;
    if (scenario == 4) s->temp = 100000;
    if (s->phase != LOAD) return;
    ++step;
    if (scenario == 0) {
        if (step == 2) s->ac = 0;
        if (step >= 2) s->battery_mw = -6500;
        if (step == 4) s->package_event = s->core_event = 1;
    } else if (scenario == 1 && step == 2) s->temp = 99000;
    else if (scenario == 2 && step == 1) s->battery_mw = -300;
}

int main(void)
{
    mount("proc","/proc","proc",0,NULL);
    mount("sysfs","/sys","sysfs",0,NULL);
    setvbuf(stdout,NULL,_IONBF,0);
    for (scenario=0; scenario<5; ++scenario) {
        struct assessment a;
        assessment_init(&a);
        step = 0;
        thermal_run(6,5,"/etc/profiles.tsv",&a);
        static char buf[TRACE_JSON_SIZE+8192];
        if (!format_assessment_json(&a,DIAG_VERSION,"fixture","","","","","","",buf,sizeof buf))
            break;
        printf("BEGIN-TRACE\n%sEND-TRACE\n",buf);
    }
    reboot(RB_POWER_OFF);
    for (;;) pause();
}
