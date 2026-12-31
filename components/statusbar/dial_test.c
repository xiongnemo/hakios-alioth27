/* Magnetic-only Compass fallback. No captured directions or device events. */
#include <assert.h>
#include <stdio.h>
#include <math.h>
#include "dial.h"

static const double rad = 0.017453292519943295;

/* Rotate a known magnetic bearing about the phone's horizontal axis.
 * A vertical phone has no horizontal +Y but a perfectly usable -Z. */
static enum dial_result pitch(double tilt, int bearing, double *angle) {
    const double s=sin(tilt*rad), c=cos(tilt*rad);
    const double n=23*cos(bearing*rad);
    struct dial_vec a={0,-s,-c};
    struct dial_vec m={-23*sin(bearing*rad),c*n-40*s,-s*n-40*c};
    return dial_project(a,m,10,10.02,8,10.03,angle);
}

static void check_tilt(void) {
    double angle;
    for (int i=0;i<360;i++) {
        assert(pitch(90,i,&angle)==DIAL_OK);
        assert(fabs(remainder(angle-i,360))<1e-9);
        for (int t=0;t<=169;t++) {
            assert(pitch(t,i,&angle)==DIAL_OK);
            assert(angle>=0 && angle<360 && fabs(remainder(angle-i,360))<1e-9);
        }
    }
    assert(pitch(169.9,30,&angle)==DIAL_OK);
    assert(pitch(170.1,30,&angle)==DIAL_TILT);
    assert(pitch(180,30,&angle)==DIAL_TILT);

    /* Roll instead of pitch. Top points NW, back points NE. Follow the
     * short way through north, including both ends of the blend. */
    double previous=315;
    int wraps=0;
    for (int i=3900;i<=6100;i++) {
        const double t=i*.01*rad, s=sin(t), c=cos(t), h=23/sqrt(2.0);
        struct dial_vec a={-s,0,-c}, m={h*c-40*s,h,-h*s-40*c};
        assert(dial_project(a,m,10,10.02,8,10.03,&angle)==DIAL_OK);
        assert(angle>=0 && angle<360);
        const double step=remainder(angle-previous,360);
        assert(step>=-1e-9 && step<.1);
        wraps+=previous-angle>180;
        if (i<=4000) assert(fabs(angle-315)<1e-9);
        if (i>=6000) assert(fabs(angle-45)<1e-9);
        previous=angle;
    }
    assert(wraps==1);
    /* Tipping away can point the blended axis directly up. */
    assert(pitch(-50,0,&angle)==DIAL_TILT);
    assert(pitch(-90,0,&angle)==DIAL_OK && fabs(angle-180)<1e-9);
    assert(dial_project((struct dial_vec){0,-1,0},(struct dial_vec){0,40,0},
                        10,10,8,10,&angle)==DIAL_FIELD);
}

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
    check_tilt();
    assert(dial_project((struct dial_vec){0,0,1},m,10,10,8,10,&angle)==DIAL_TILT);
    assert(dial_project((struct dial_vec){0,0,-2},m,10,10,8,10,&angle)==DIAL_ACCEL);
    assert(dial_project(flat,(struct dial_vec){0,0,40},10,10,8,10,&angle)==DIAL_FIELD);
    assert(dial_project(flat,(struct dial_vec){2,1,5},10,10,8,10,&angle)==DIAL_FIELD);
    assert(dial_project(flat,(struct dial_vec){500,10,1},10,10,8,10,&angle)==DIAL_FIELD);
    assert(dial_project(flat,(struct dial_vec){NAN,0,10},10,10,8,10,&angle)==DIAL_FIELD);
    assert(dial_project(flat,m,9.99,10,10,10.01,&angle)==DIAL_AGE); /* previous session */
    puts("Compass dial PASS");
}
