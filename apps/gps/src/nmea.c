/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nmea.h"
#include <math.h>
#include <string.h>
static const char *systems[] = {"GPS", "GLONASS", "Galileo", "BeiDou", "QZSS", "その他"};
static void nofix(Nmea *n)
{
    n->fix=0;
    n->latitude=n->longitude=n->altitude=n->speed=n->course=NAN;
}
void nmea_init(Nmea *n) { memset(n,0,sizeof(*n)); nofix(n); n->hdop=NAN; }
static double number(const char *s, double low, double high)
{
    if (!*s) return NAN;
    char *end; double v=g_ascii_strtod(s,&end);
    return *end || !isfinite(v) || v<low || v>high ? NAN : v;
}
static guint integer(const char *s, guint high)
{
    double v=number(s,0,high); return !isfinite(v) || floor(v)!=v ? 0 : v;
}
static int system_id(const char *s)
{
    if (g_str_has_prefix(s,"GP")) return 0;
    if (g_str_has_prefix(s,"GL")) return 1;
    if (g_str_has_prefix(s,"GA")) return 2;
    if (g_str_has_prefix(s,"GB") || g_str_has_prefix(s,"BD")) return 3;
    if (g_str_has_prefix(s,"GQ")) return 4;
    return 5;
}
static int gn_system(guint prn)
{
    if (prn>=1 && prn<=32) return 0;
    if (prn>=65 && prn<=96) return 1;
    if (prn>=301 && prn<=336) return 2;
    if (prn>=201 && prn<=237) return 3;
    if (prn>=193 && prn<=200) return 4;
    return 5;
}
static double coordinate(const char *s, const char *hem, gboolean lat)
{
    double raw=number(s,0,lat?9000:18000);
    if (!isfinite(raw) || strlen(hem)!=1 || !strchr(lat?"NS":"EW",*hem)) return NAN;
    double deg=floor(raw/100), min=raw-deg*100;
    if (min>=60 || deg+min/60>(lat?90:180)) return NAN;
    return (deg+min/60)*((*hem=='S'||*hem=='W')?-1:1);
}
static gboolean position(Nmea *n, char **v, int la, int lo, gint64 now)
{
    double lat=coordinate(v[la],v[la+1],TRUE), lon=coordinate(v[lo],v[lo+1],FALSE);
    if (!isfinite(lat) || !isfinite(lon)) { nofix(n); return FALSE; }
    n->latitude=lat; n->longitude=lon; n->last_fix=n->last_position=now;
    if (!n->fix) n->fix=2;
    return TRUE;
}
static void utc(Nmea *n, const char *time, const char *date)
{
    if (date && strlen(date)==6 && strspn(date,"0123456789")==6) {
        guint d=(date[0]-'0')*10+date[1]-'0', m=(date[2]-'0')*10+date[3]-'0';
        guint y=2000+(date[4]-'0')*10+date[5]-'0';
        if (g_date_valid_dmy(d,m,y)) g_snprintf(n->date,sizeof(n->date),"%04u-%02u-%02u",y,m,d);
    }
    double t=number(time,0,235959.999);
    if (!isfinite(t) || strlen(time)<6 || !*n->date) return;
    int h=t/10000, m=((int)t/100)%100, s=(int)t%100;
    if (h>23 || m>59 || s>59) return;
    g_snprintf(n->utc,sizeof(n->utc),"%sT%02d:%02d:%02dZ",n->date,h,m,s);
}
gboolean nmea_parse(Nmea *n, const char *sentence, gint64 now)
{
    gsize len=strlen(sentence);
    if (len<10 || len>1024 || sentence[0]!='$') return FALSE;
    const char *star=strchr(sentence,'*');
    if (!star || strlen(star)<3 || strspn(star+3,"\r\n")!=strlen(star+3) || !g_ascii_isxdigit(star[1]) || !g_ascii_isxdigit(star[2])) return FALSE;
    guint sum=0; for (const char *p=sentence+1;p<star;p++) sum^=(guint8)*p;
    if (sum!=(guint)(g_ascii_xdigit_value(star[1])*16+g_ascii_xdigit_value(star[2]))) return FALSE;
    g_autofree char *body=g_strndup(sentence+1,star-sentence-1);
    g_auto(GStrv) v=g_strsplit(body,",",-1); guint c=g_strv_length(v);
    if (strlen(v[0])!=5) return FALSE;
    int sys=system_id(v[0]); const char *type=v[0]+2;
    if (sys==5 && !g_str_has_prefix(v[0],"GN")) return FALSE;
    if (g_str_equal(type,"GGA") && c>=15) {
        utc(n,v[1],NULL); n->used=integer(v[7],128); n->hdop=number(v[8],0,999);
        if (!integer(v[6],8)) { nofix(n); n->last_position=now; return TRUE; }
        if (position(n,v,2,4,now)) n->altitude=g_str_equal(v[10],"M")?number(v[9],-15000,100000):NAN;
        return TRUE;
    }
    if (g_str_equal(type,"RMC") && c>=10) {
        utc(n,v[1],v[9]);
        if (!g_str_equal(v[2],"A") || (c>12 && g_str_equal(v[12],"N"))) { nofix(n); n->last_position=now; return TRUE; }
        if (position(n,v,3,5,now)) { n->speed=number(v[7],0,10000)*0.514444444; n->course=number(v[8],0,360); }
        return TRUE;
    }
    if (g_str_equal(type,"GSA") && c>=18) {
        guint fix=integer(v[2],3);
        if (fix>=2 || !n->fix) n->hdop=number(v[16],0,999);
        /* NMEA 4.10 system IDs for a GN talker; older GN sentences use PRN ranges. */
        if (sys==5 && c>18) {
            guint id=integer(v[18],6);
            if (id>=1 && id<=5) sys=id-1;
        }
        n->dimensions[sys]=fix;n->gsa_seen[sys]=now;
        guint combined=0;
        for (guint i=0;i<6;i++) if (now-n->gsa_seen[i]<=15*G_USEC_PER_SEC) combined=MAX(combined,n->dimensions[i]);
        if (combined<2) nofix(n); else if (isfinite(n->latitude)) n->fix=combined;
        memset(n->used_prn[sys],0,sizeof(n->used_prn[sys]));
        for (guint i=0;i<12;i++) n->used_prn[sys][i]=integer(v[3+i],999);
        return TRUE;
    }
    if (g_str_equal(type,"GSV") && c>=4) {
        guint total=integer(v[1],32), part=integer(v[2],32), reported=integer(v[3],SAT_MAX);
        if (!total || !part || part>total) return FALSE;
        Sky *sky=&n->sky[sys];
        if (part==1) {sky->pending_count=0;sky->next=1;sky->total=total;}
        if (part!=sky->next || total!=sky->total) return FALSE;
        for (guint i=4;i+3<c;i+=4) {
            guint prn=integer(v[i],999); if (!prn || sky->pending_count>=SAT_MAX) continue;
            Satellite *sat=&sky->pending[sky->pending_count++]; memset(sat,0,sizeof(*sat));
            g_strlcpy(sat->system,systems[sys==5?gn_system(prn):sys],sizeof(sat->system));
            sat->prn=prn;sat->elevation=number(v[i+1],0,90);sat->azimuth=number(v[i+2],0,359);sat->snr=number(v[i+3],0,99);sat->seen=now;
        }
        sky->next++;
        if (part==total) {
            sky->count=sky->pending_count;sky->reported=reported;sky->seen=now;
            memcpy(sky->sats,sky->pending,sky->count*sizeof(Satellite));sky->next=0;
        }
        return TRUE;
    }
    return FALSE;
}
void nmea_expire(Nmea *n, gint64 now)
{
    if (n->last_position && now-n->last_position>5*G_USEC_PER_SEC) { nofix(n); n->hdop=NAN; n->used=0; }
    guint dimension=2;
    for (guint i=0;i<G_N_ELEMENTS(n->sky);i++) {
        if (n->sky[i].seen && now-n->sky[i].seen>15*G_USEC_PER_SEC) memset(&n->sky[i],0,sizeof(Sky));
        if (n->gsa_seen[i] && now-n->gsa_seen[i]>15*G_USEC_PER_SEC) {
            memset(n->used_prn[i],0,sizeof(n->used_prn[i]));n->dimensions[i]=0;n->gsa_seen[i]=0;
        }
        dimension=MAX(dimension,n->dimensions[i]);
    }
    if (n->fix) n->fix=dimension;
}
guint nmea_satellites(const Nmea *n, Satellite *out, guint capacity)
{
    guint count=0;
    for (guint i=0;i<G_N_ELEMENTS(n->sky);i++) for (guint j=0;j<n->sky[i].count;j++) {
        Satellite sat=n->sky[i].sats[j]; int sys=system_id("??");
        for (guint s=0;s<6;s++) if (g_str_equal(sat.system,systems[s])) sys=s;
        sat.used=FALSE;
        for (guint k=0;k<12;k++) if (n->fix && (n->used_prn[sys][k]==sat.prn || n->used_prn[5][k]==sat.prn)) sat.used=TRUE;
        gboolean duplicate=FALSE;
        for (guint k=0;k<count;k++) if (out[k].prn==sat.prn && g_str_equal(out[k].system,sat.system)) duplicate=TRUE;
        if (!duplicate && count<capacity) out[count++]=sat;
    }
    return count;
}
