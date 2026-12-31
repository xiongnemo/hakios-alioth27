/* Magnetic-only Compass fallback. No captured directions or device events. */
#include <assert.h>
#include <stdio.h>
#include <math.h>
#include "dial.h"
int main(void) {
    assert(!dial_enabled("mag_dial=1"));
    assert(!dial_enabled("slpi_mag=1"));
    assert(!dial_enabled("slpi_mag=1 mag_dial=1 mag_dial=0"));
    assert(!dial_enabled("slpi_mag=1 slpi_mag=1 mag_dial=1"));
    assert(!dial_enabled("xslpi_mag=1 mag_dial=1"));
    assert(!dial_enabled("slpi_mag=1 mag_dial=10"));
    assert(dial_enabled("slpi_mag=1 mag_trace=1 mag_dial=1"));
    struct dial_state s = {0};
    assert(!dial_poll(&s, 1, 1, 4, 0, 1.0));
    assert(!dial_poll(&s, 1, 1, 4, 0, 1.49));
    assert(dial_poll(&s, 1, 1, 4, 0, 1.51));
    assert(!dial_poll(&s, 1, 1, 4, 1, 1.52));  /* native motion wins */
    assert(!dial_poll(&s, 1, 1, 4, 0, 1.53));
    assert(!dial_poll(&s, 0, 1, 4, 0, 2.1));
    assert(!dial_poll(&s, 1, 0, 4, 0, 3));
    assert(!dial_poll(&s, 1, 1, 8, 0, 4)); /* never replace true north */
    assert(!dial_poll(&s, 1, 1, 1, 0, 6));
    const struct dial_vec flat = {0,0,-1};
    struct dial_vec m = {0,23,-40};
    double angle;
    for (int i=0;i<360;i++) {
        const double t=i*0.017453292519943295;
        m.x=-23*sin(t); m.y=23*cos(t);
        assert(dial_project(flat,m,10,10.02,8,10.03,&angle)==DIAL_OK && fabs(angle-i)<1e-9);
        /* Same bearing, phone tilted about the horizontal screen axis. */
        struct dial_vec tilt = {0,-.6,-.8};
        struct dial_vec mt = {m.x,.8*m.y+.6*m.z,.8*m.z-.6*m.y};
        assert(dial_project(tilt,mt,10,10.01,8,10.05,&angle)==DIAL_OK && fabs(angle-i)<1e-9);
    }
    for (int i=0;i<100;i++) assert(dial_project(flat,m,10,10,8,10.005,&angle)==DIAL_OK);
    assert(dial_project(flat,m,9,9.02,8,10,&angle)==DIAL_AGE);
    assert(dial_project(flat,m,10.003,10,8,10,&angle)==DIAL_AGE);
    assert(dial_project(flat,m,10,10.11,8,10.12,&angle)==DIAL_AGE);
    assert(dial_project(flat,m,NAN,10,8,10,&angle)==DIAL_AGE);
    assert(dial_project((struct dial_vec){0,-1,0},m,10,10,8,10,&angle)==DIAL_TILT);
    assert(dial_project((struct dial_vec){0,0,1},m,10,10,8,10,&angle)==DIAL_TILT);
    assert(dial_project((struct dial_vec){0,0,-2},m,10,10,8,10,&angle)==DIAL_ACCEL);
    assert(dial_project(flat,(struct dial_vec){0,0,40},10,10,8,10,&angle)==DIAL_FIELD);
    assert(dial_project(flat,(struct dial_vec){2,1,5},10,10,8,10,&angle)==DIAL_FIELD);
    assert(dial_project(flat,(struct dial_vec){500,10,1},10,10,8,10,&angle)==DIAL_FIELD);
    assert(dial_project(flat,(struct dial_vec){NAN,0,10},10,10,8,10,&angle)==DIAL_FIELD);
    assert(dial_project(flat,m,9.99,10,10,10.01,&angle)==DIAL_AGE); /* previous session */
    puts("Compass dial PASS");
}
