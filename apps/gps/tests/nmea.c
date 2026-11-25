/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../src/nmea.h"
#include <math.h>
static Nmea n;
static gint64 now=10*G_USEC_PER_SEC;
static char *sentence(const char *body)
{guint sum=0;for(const char *p=body;*p;p++)sum^=(guint8)*p;return g_strdup_printf("$%s*%02X\r\n",body,sum);}
static void parse(const char *body)
{g_autofree char *s=sentence(body);g_assert_true(nmea_parse(&n,s,now));}
static void fix(void)
{
    nmea_init(&n);g_assert_true(isnan(n.latitude));
    parse("GPGGA,120000.00,3500.0000,N,13500.0000,E,1,04,1.2,12.5,M,0.0,M,,");
    g_assert_cmpuint(n.fix,==,2);g_assert_cmpfloat(n.latitude,==,35);g_assert_cmpfloat(n.longitude,==,135);g_assert_cmpfloat(n.altitude,==,12.5);g_assert_cmpuint(n.used,==,4);
    parse("GPRMC,120000.00,A,3500.0000,N,13500.0000,E,2.0,90.0,151126,,,A");
    g_assert_cmpstr(n.utc,==,"2026-11-15T12:00:00Z");g_assert_cmpfloat_with_epsilon(n.speed,1.028888888,0.000001);
    parse("GPGSA,A,3,01,02,03,04,,,,,,,,,1.5,1.2,1.8");g_assert_cmpuint(n.fix,==,3);
    parse("GLGSA,A,1,,,,,,,,,,,,,99.0,99.0,99.0");g_assert_cmpuint(n.fix,==,3);
    nmea_expire(&n,now+6*G_USEC_PER_SEC);g_assert_cmpuint(n.fix,==,0);g_assert_true(isnan(n.latitude));g_assert_cmpint(n.last_fix,==,now);
}
static void invalid(void)
{
    nmea_init(&n);
    g_autofree char *s=sentence("GPGGA,120000.00,3500.0000,N,13500.0000,E,1,04,1.2,12.5,M,0,M,,");
    s[8]='9';g_assert_false(nmea_parse(&n,s,now));g_assert_cmpuint(n.fix,==,0);
    g_assert_false(nmea_parse(&n,"$GPGGA,1",now));g_assert_false(nmea_parse(&n,"$GPGGA,1*GG",now));
    parse("GPGGA,120000.00,,,,,0,00,,,,,,,");g_assert_cmpuint(n.fix,==,0);g_assert_true(isnan(n.latitude));g_assert_true(isnan(n.hdop));
    parse("GPRMC,120000.00,V,,,,,,,151126,,,N");g_assert_true(isnan(n.speed));
    parse("GPGGA,120001,3599,N,13500,E,1,01,1,3,M,0,M,,");g_assert_cmpuint(n.fix,==,0);
    parse("GPGGA,120002,3500,X,13500,E,1,01,1,3,M,0,M,,");g_assert_cmpuint(n.fix,==,0);
    parse("GPRMC,120003,A,3500,S,13500,W,,,151126,,,A");g_assert_cmpfloat(n.latitude,==,-35);g_assert_cmpfloat(n.longitude,==,-135);g_assert_true(isnan(n.course));
}
static void satellites(void)
{
    nmea_init(&n);Satellite sats[SAT_MAX];
    parse("GPGSV,2,1,05,01,45,100,30,02,30,150,,03,20,200,00,04,10,250,15");g_assert_cmpuint(nmea_satellites(&n,sats,SAT_MAX),==,0);
    parse("GPGSV,2,2,05,05,60,300,40");g_assert_cmpuint(nmea_satellites(&n,sats,SAT_MAX),==,5);
    g_assert_true(isnan(sats[1].snr));g_assert_cmpfloat(sats[2].snr,==,0);
    parse("GLGSV,1,1,02,65,30,050,25,66,,,20");g_assert_cmpuint(nmea_satellites(&n,sats,SAT_MAX),==,7);
    g_assert_cmpstr(sats[5].system,==,"GLONASS");g_assert_true(isnan(sats[6].elevation));
    parse("GPGGA,120000,3500,N,13500,E,1,03,1,12,M,0,M,,");
    parse("GPGSA,A,3,01,02,,,,,,,,,,,1,1,1");
    parse("GLGSA,A,3,65,,,,,,,,,,,,1,1,1");
    nmea_satellites(&n,sats,SAT_MAX);g_assert_true(sats[0].used);g_assert_true(sats[1].used);g_assert_false(sats[2].used);g_assert_true(sats[5].used);
    parse("GLGSV,1,1,00");g_assert_cmpuint(nmea_satellites(&n,sats,SAT_MAX),==,5);
    g_autofree char *s=sentence("GPGSV,2,2,05,05,60,300,40");g_assert_false(nmea_parse(&n,s,now));
    nmea_expire(&n,now+16*G_USEC_PER_SEC);g_assert_cmpuint(nmea_satellites(&n,sats,SAT_MAX),==,0);
    now+=16*G_USEC_PER_SEC;
    parse("GPGGA,120016,3500,N,13500,E,1,01,1,12,M,0,M,,");
    parse("GPGSV,1,1,01,01,45,100,30");nmea_satellites(&n,sats,SAT_MAX);g_assert_false(sats[0].used);
    g_assert_cmpuint(n.fix,==,2);
}
int main(int argc,char **argv)
{g_test_init(&argc,&argv,NULL);g_test_add_func("/nmea/fix",fix);g_test_add_func("/nmea/invalid-empty",invalid);g_test_add_func("/nmea/gps-glonass-gsv",satellites);return g_test_run();}
