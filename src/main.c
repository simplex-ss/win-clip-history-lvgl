/* win-clip-history-lvgl — LVGL/C recreation of the Rust+Slint win-clip-history.
 * Grey-only layered theme, per-card text viewports with side gutters,
 * outer list with side scrollbar, draggable borderless window, Super+V
 * hotkey (X11 grab), clipboard watcher, single-instance socket. */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE 1
#include "lvgl.h"
#include "icons.h"
#include <SDL2/SDL.h>
#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_ENTRIES 50
#define WIN_W 456
#define WIN_H 584

/* ---------- colours ---------- */
#define COL_PANEL    0x0A0B0D
#define COL_CARD     0x131416
#define COL_CARD_HOV 0x1A1C1F
#define COL_CARD_SEL 0x1E2024
#define COL_BORDER   0x26282C
#define COL_SEL_BORD 0xC9CDD2
#define COL_TRACK    0x0F1012
#define COL_THUMB    0x596068
#define COL_THUMB_HI 0x9BA1A8
#define COL_WHITE    0xFFFFFF
#define COL_TEXT2    0xC9CDD2
#define COL_META     0xAEB4BC
#define COL_MUTED    0x8A9199

/* ---------- small utils ---------- */
static char *xstrdup(const char *s) { if(!s) return NULL; char *p = strdup(s); if(!p){perror("strdup"); exit(1);} return p; }
static void *xmalloc(size_t n){ void *p=malloc(n?n:1); if(!p){perror("malloc"); exit(1);} return p; }
static void *xrealloc(void *p,size_t n){ void *q=realloc(p,n?n:1); if(!q){perror("realloc"); exit(1);} return q; }

typedef struct { char *buf; size_t len, cap; } SB;
static void sb_init(SB *s){ s->cap=256; s->len=0; s->buf=xmalloc(s->cap); s->buf[0]=0; }
static void sb_putn(SB *s,const char *p,size_t n){ if(s->len+n+1>s->cap){ while(s->len+n+1>s->cap) s->cap*=2; s->buf=xrealloc(s->buf,s->cap);} memcpy(s->buf+s->len,p,n); s->len+=n; s->buf[s->len]=0; }
static void sb_puts(SB *s,const char *p){ sb_putn(s,p,strlen(p)); }
static void sb_putc(SB *s,char c){ sb_putn(s,&c,1); }

static bool is_blank(const char *s){ if(!s) return true; for(;*s;s++) if(*s!=' '&&*s!='\t'&&*s!='\n'&&*s!='\r'&&*s!='\v'&&*s!='\f') return false; return true; }
static size_t utf8_count(const char *s){ size_t n=0; for(const unsigned char *p=(const unsigned char*)s;*p;p++) if((*p&0xC0)!=0x80) n++; return n; }
static void utf8_encode(SB *s, uint32_t cp){
  char b[4]; int n=0;
  if(cp<0x80){ b[0]=(char)cp; n=1; }
  else if(cp<0x800){ b[0]=0xC0|(cp>>6); b[1]=0x80|(cp&0x3F); n=2; }
  else if(cp<0x10000){ b[0]=0xE0|(cp>>12); b[1]=0x80|((cp>>6)&0x3F); b[2]=0x80|(cp&0x3F); n=3; }
  else { b[0]=0xF0|(cp>>18); b[1]=0x80|((cp>>12)&0x3F); b[2]=0x80|((cp>>6)&0x3F); b[3]=0x80|(cp&0x3F); n=4; }
  sb_putn(s,b,n);
}
static bool mkdir_p(const char *path){ /* path is a directory */
  if(!path||!*path) return true;
  char *tmp=xstrdup(path); size_t len=strlen(tmp);
  if(len>1&&tmp[len-1]=='/') tmp[len-1]=0;
  for(char *p=tmp+1;*p;p++){ if(*p=='/'){ *p=0; mkdir(tmp,0755); *p='/'; } }
  int r=mkdir(tmp,0755); free(tmp); return r==0||errno==EEXIST;
}
static char *dir_of(const char *path){ const char *s=strrchr(path,'/'); if(!s) return xstrdup("."); if(s==path) return xstrdup("/"); size_t n=s-path; char *d=xmalloc(n+1); memcpy(d,path,n); d[n]=0; return d; }

/* ---------- history store ---------- */
typedef struct { char *text; long long ts; } Entry;
static Entry *g_entries=NULL; static int g_count=0, g_cap=0;
static char *g_hist_path=NULL;
static char g_filter[1024]; static int g_filter_len=0;
static int g_selected=0;
static int *g_visible=NULL; static int g_visible_count=0, g_visible_cap=0;
static bool g_clear_armed=false;
static char *g_last_seen=NULL;
static bool g_no_watcher=false;

static char *data_dir_winclip(void){
  const char *x=getenv("XDG_DATA_HOME");
  SB s; sb_init(&s);
  if(x&&*x){ sb_puts(&s,x); sb_puts(&s,"/win-clip-history"); }
  else { const char *h=getenv("HOME"); if(!h) h="."; sb_puts(&s,h); sb_puts(&s,"/.local/share/win-clip-history"); }
  return s.buf;
}
static void compute_hist_path(void){
  const char *e=getenv("WIN_CLIP_HISTORY_FILE");
  if(e&&*e){ g_hist_path=xstrdup(e); return; }
  char *d=data_dir_winclip(); SB s; sb_init(&s); sb_puts(&s,d); sb_puts(&s,"/history.json"); free(d); g_hist_path=s.buf;
}
static long long now_ts(void){ return (long long)time(NULL); }

static void entries_reserve(int need){ if(need>g_cap){ g_cap=need*2+16; g_entries=xrealloc(g_entries,(size_t)g_cap*sizeof(Entry)); } }
static void entries_insert_top(const char *text,long long ts){
  entries_reserve(g_count+1);
  memmove(&g_entries[1],&g_entries[0],(size_t)g_count*sizeof(Entry));
  g_entries[0].text=xstrdup(text); g_entries[0].ts=ts; g_count++;
  if(g_count>MAX_ENTRIES){ free(g_entries[MAX_ENTRIES].text); g_count=MAX_ENTRIES; }
}

/* JSON parser */
typedef struct { const char *p; } JPar;
static void j_ws(JPar *j){ while(*j->p==' '||*j->p=='\t'||*j->p=='\n'||*j->p=='\r') j->p++; }
static bool j_expect(JPar *j,char c){ j_ws(j); if(*j->p==c){ j->p++; return true;} return false; }
static bool hex4(const char *p,uint32_t *out){ uint32_t v=0; for(int i=0;i<4;i++){ char c=p[i]; v<<=4; if(c>='0'&&c<='9') v|=c-'0'; else if(c>='a'&&c<='f') v|=c-'a'+10; else if(c>='A'&&c<='F') v|=c-'A'+10; else return false; } *out=v; return true; }
static char *j_string(JPar *j){
  j_ws(j); if(*j->p!='"') return NULL; j->p++;
  SB s; sb_init(&s);
  while(*j->p&&*j->p!='"'){
    unsigned char c=(unsigned char)*j->p;
    if(c=='\\'){
      j->p++; char e=*j->p; if(!e){ free(s.buf); return NULL; } j->p++;
      switch(e){
        case '"': sb_putc(&s,'"'); break; case '\\': sb_putc(&s,'\\'); break; case '/': sb_putc(&s,'/'); break;
        case 'b': sb_putc(&s,'\b'); break; case 'f': sb_putc(&s,'\f'); break; case 'n': sb_putc(&s,'\n'); break;
        case 'r': sb_putc(&s,'\r'); break; case 't': sb_putc(&s,'\t'); break;
        case 'u': { uint32_t cp; if(!hex4(j->p,&cp)){ free(s.buf); return NULL; } j->p+=4;
          if(cp>=0xD800&&cp<=0xDBFF&&j->p[0]=='\\'&&j->p[1]=='u'){ uint32_t lo; if(hex4(j->p+2,&lo)&&lo>=0xDC00&&lo<=0xDFFF){ cp=0x10000+((cp-0xD800)<<10)+(lo-0xDC00); j->p+=6; } }
          utf8_encode(&s,cp); break; }
        default: sb_putc(&s,e); break;
      }
    } else { sb_putc(&s,(char)c); j->p++; }
  }
  if(*j->p!='"'){ free(s.buf); return NULL; } j->p++; return s.buf;
}
static bool j_skip(JPar *j){
  j_ws(j); char c=*j->p;
  if(c=='"'){ char *s=j_string(j); if(!s) return false; free(s); return true; }
  if(c=='{'){ j->p++; j_ws(j); if(*j->p=='}'){j->p++;return true;} while(1){ char *k=j_string(j); if(!k) return false; free(k); if(!j_expect(j,':')) return false; if(!j_skip(j)) return false; j_ws(j); if(*j->p==','){j->p++;continue;} if(*j->p=='}'){j->p++;return true;} return false; } }
  if(c=='['){ j->p++; j_ws(j); if(*j->p==']'){j->p++;return true;} while(1){ if(!j_skip(j)) return false; j_ws(j); if(*j->p==','){j->p++;continue;} if(*j->p==']'){j->p++;return true;} return false; } }
  if(!strncmp(j->p,"true",4)){j->p+=4;return true;} if(!strncmp(j->p,"false",5)){j->p+=5;return true;} if(!strncmp(j->p,"null",4)){j->p+=4;return true;}
  if(c=='-'||(c>='0'&&c<='9')){ while(*j->p&&strchr("0123456789.eE+-",*j->p)) j->p++; return true; }
  return false;
}
static bool j_number(JPar *j,long long *out){ j_ws(j); char *end=NULL; long long v=strtoll(j->p,&end,10); if(end==j->p) return false; /* skip fractional/exponent */ j->p=end; while(*j->p&&(strchr(".eE+-0123456789",*j->p))) { if((*j->p=='+'||*j->p=='-')&&!(j->p[-1]=='e'||j->p[-1]=='E')) break; j->p++; } *out=v; return true; }
static bool j_entries_array(JPar *j){
  if(!j_expect(j,'[')) return false;
  j_ws(j); if(*j->p==']'){ j->p++; return true; }
  while(1){
    if(!j_expect(j,'{')){
      /* tolerate stray values */
      if(!j_skip(j)) return false;
    } else {
      char *text=NULL; long long ts=0;
      j_ws(j);
      if(*j->p!='}'){
        while(1){
          char *key=j_string(j); if(!key){ free(text); return false; }
          if(!j_expect(j,':')){ free(key); free(text); return false; }
          if(!strcmp(key,"text")){ free(text); text=j_string(j); }
          else if(!strcmp(key,"timestamp")){ j_number(j,&ts); }
          else if(!j_skip(j)){ free(key); free(text); return false; }
          free(key);
          j_ws(j); if(*j->p==','){ j->p++; continue; } break;
        }
      }
      if(!j_expect(j,'}')){ free(text); return false; }
      if(text&&!is_blank(text)){
        bool dup=false; for(int i=0;i<g_count;i++) if(!strcmp(g_entries[i].text,text)) dup=true;
        if(!dup&&g_count<MAX_ENTRIES){ entries_reserve(g_count+1); g_entries[g_count].text=text; g_entries[g_count].ts=ts; g_count++; text=NULL; }
      }
      free(text);
    }
    j_ws(j); if(*j->p==','){ j->p++; continue; } if(*j->p==']'){ j->p++; break; } return false;
  }
  return true;
}
static void history_load(void){
  FILE *f=fopen(g_hist_path,"rb"); if(!f) return;
  SB s; sb_init(&s); char buf[8192]; size_t n; while((n=fread(buf,1,sizeof buf,f))>0) sb_putn(&s,buf,n); fclose(f);
  JPar j={s.buf}; j_ws(&j); bool ok=false;
  if(*j.p=='{'){
    j.p++; j_ws(&j);
    if(*j.p!='}'){
      while(1){
        char *key=j_string(&j); if(!key) break;
        if(!j_expect(&j,':')){ free(key); break; }
        if(!strcmp(key,"entries")){ ok=j_entries_array(&j); free(key); break; }
        free(key); if(!j_skip(&j)) break;
        j_ws(&j); if(*j.p==','){j.p++;continue;} break;
      }
    }
  } else if(*j.p=='['){ ok=j_entries_array(&j); }
  (void)ok; free(s.buf);
}
static void json_escape_write(FILE *f,const char *s){
  fputc('"',f);
  for(const unsigned char *p=(const unsigned char*)s;*p;p++){
    unsigned char c=*p;
    switch(c){ case '"': fputs("\\\"",f); break; case '\\': fputs("\\\\",f); break; case '\b': fputs("\\b",f); break; case '\f': fputs("\\f",f); break; case '\n': fputs("\\n",f); break; case '\r': fputs("\\r",f); break; case '\t': fputs("\\t",f); break;
      default: if(c<0x20) fprintf(f,"\\u%04x",c); else fputc(c,f); }
  }
  fputc('"',f);
}
static void history_save(void){
  char *dir=dir_of(g_hist_path); mkdir_p(dir); free(dir);
  SB tmp; sb_init(&tmp); sb_puts(&tmp,g_hist_path); sb_puts(&tmp,".tmp");
  FILE *f=fopen(tmp.buf,"wb"); if(!f){ free(tmp.buf); return; }
  fputs("{\n  \"entries\": [",f);
  for(int i=0;i<g_count;i++){
    if(i) fputc(',',f);
    fputs("\n    {\n      \"text\": ",f); json_escape_write(f,g_entries[i].text);
    fprintf(f,",\n      \"timestamp\": %lld\n    }",g_entries[i].ts);
  }
  if(g_count) fputs("\n  ]\n}",f); else fputs("]\n}",f);
  fflush(f); fsync(fileno(f)); fclose(f);
  rename(tmp.buf,g_hist_path); free(tmp.buf);
}
static bool history_push(const char *text){
  if(is_blank(text)) return false;
  if(g_count>0&&!strcmp(g_entries[0].text,text)) return false;
  /* remove dup */
  for(int i=0;i<g_count;i++) if(!strcmp(g_entries[i].text,text)){ free(g_entries[i].text); memmove(&g_entries[i],&g_entries[i+1],(size_t)(g_count-i-1)*sizeof(Entry)); g_count--; break; }
  entries_insert_top(text,now_ts()); history_save(); return true;
}
static bool history_clear(void){ if(!g_count) return false; for(int i=0;i<g_count;i++) free(g_entries[i].text); g_count=0; history_save(); return true; }
static bool history_remove_at(int idx){ if(idx<0||idx>=g_count) return false; free(g_entries[idx].text); memmove(&g_entries[idx],&g_entries[idx+1],(size_t)(g_count-idx-1)*sizeof(Entry)); g_count--; history_save(); return true; }

/* ASCII case-insensitive substring (plus UTF-8 byte passthrough) */
static char lower_ascii(char c){ return (c>='A'&&c<='Z')? c+32:c; }
static bool ci_contains(const char *hay,const char *needle){
  size_t nl=strlen(needle); if(!nl) return true;
  for(const char *p=hay;*p;p++){ size_t i=0; while(i<nl&&p[i]&&lower_ascii(p[i])==lower_ascii(needle[i])) i++; if(i==nl) return true; }
  return false;
}
static void compute_visible(void){
  /* trimmed filter */
  const char *f=g_filter; while(*f==' '||*f=='\t') f++;
  char q[1024]; size_t ql=strlen(f); while(ql>0&&(f[ql-1]==' '||f[ql-1]=='\t')) ql--; if(ql>=sizeof q) ql=sizeof q-1; memcpy(q,f,ql); q[ql]=0;
  if(g_visible_count>g_visible_cap){} /* cap handled below */
  if(MAX_ENTRIES>g_visible_cap){ g_visible_cap=MAX_ENTRIES; g_visible=xrealloc(g_visible,(size_t)g_visible_cap*sizeof(int)); }
  g_visible_count=0;
  for(int i=0;i<g_count;i++) if(!*q||ci_contains(g_entries[i].text,q)) g_visible[g_visible_count++]=i;
}
static void format_time_str(long long ts,char *out,size_t outsz){
  time_t t=(time_t)ts; struct tm dt; localtime_r(&t,&dt);
  time_t now=time(NULL); struct tm dn; localtime_r(&now,&dn);
  char buf[64];
  if(dt.tm_year==dn.tm_year&&dt.tm_yday==dn.tm_yday) strftime(buf,sizeof buf,"%H:%M today",&dt);
  else { time_t yest=now-86400; struct tm dy; localtime_r(&yest,&dy); if(dt.tm_year==dy.tm_year&&dt.tm_yday==dy.tm_yday) strftime(buf,sizeof buf,"%H:%M yesterday",&dt); else strftime(buf,sizeof buf,"%d %b %H:%M",&dt); }
  snprintf(out,outsz,"%s",buf);
}

/* ---------- clipboard / injection subprocess helpers ---------- */
static bool on_wayland(void){ const char *w=getenv("WAYLAND_DISPLAY"); return w&&*w; }
static char *run_get_impl(char *const argv[]){
  /* build a quoted command for popen (argv are all our own literals) */
  SB cmd; sb_init(&cmd);
  for(int i=0;argv[i];i++){ if(i) sb_putc(&cmd,' '); sb_puts(&cmd,argv[i]); }
  FILE *fp=popen(cmd.buf,"r"); free(cmd.buf); if(!fp) return NULL;
  SB s; sb_init(&s); char buf[8192]; size_t n; while((n=fread(buf,1,sizeof buf,fp))>0) sb_putn(&s,buf,n);
  int rc=pclose(fp); if(rc!=0||s.len==0){ free(s.buf); return NULL; } return s.buf;
}
/* fork/exec pipe implementations: */
static char *clip_get(void){
  if(on_wayland()){ char *a[]={"wl-paste","--no-newline",NULL}; char *r=run_get_impl(a); if(r) return r; }
  { char *a[]={"xclip","-selection","clipboard","-o",NULL}; char *r=run_get_impl(a); if(r) return r; }
  { char *a[]={"xsel","--clipboard","--output",NULL}; char *r=run_get_impl(a); if(r) return r; }
  return NULL;
}
static bool run_with_stdin(char *const argv[],const char *text){
  int fds[2]; if(pipe(fds)!=0) return false;
  pid_t pid=fork(); if(pid<0){ close(fds[0]); close(fds[1]); return false; }
  if(pid==0){
    close(fds[1]); dup2(fds[0],0); close(fds[0]);
    int dn=open("/dev/null",1); if(dn>=0){ dup2(dn,1); dup2(dn,2); close(dn); }
    execvp(argv[0],argv); _exit(127);
  }
  close(fds[0]);
  const char *p=text; size_t left=strlen(text);
  while(left){ ssize_t w=write(fds[1],p,left); if(w<=0){ if(errno==EINTR) continue; break; } p+=w; left-=w; }
  close(fds[1]);
  int st=0; while(waitpid(pid,&st,0)<0&&errno==EINTR) {}
  return WIFEXITED(st)&&WEXITSTATUS(st)==0;
}
/* Run argv with no stdin (stdout/stderr to /dev/null), true on exit 0. */
static bool run_argv(char *const argv[]){
  pid_t pid=fork(); if(pid<0) return false;
  if(pid==0){
    int dn=open("/dev/null",2);
    if(dn>=0){ dup2(dn,0); dup2(dn,1); dup2(dn,2); }
    execvp(argv[0],argv); _exit(127);
  }
  int st=0; while(waitpid(pid,&st,0)<0&&errno==EINTR) {}
  return WIFEXITED(st)&&WEXITSTATUS(st)==0;
}
/* Paste chords: normal apps Ctrl+V, terminals Ctrl+Shift+V (Ctrl+V is
 * quoted-insert in shells), xterm Shift+Insert. */
enum { CHORD_CTRL_V, CHORD_CTRL_SHIFT_V, CHORD_SHIFT_INSERT };
static int classify_chord(const char *cls){
  char buf[128]; size_t i; if(!cls) return CHORD_CTRL_V;
  for(i=0;cls[i]&&i<sizeof(buf)-1;i++) buf[i]=tolower((unsigned char)cls[i]); buf[i]=0;
  if(!strcmp(buf,"xterm")||!strcmp(buf,"uxterm")) return CHORD_SHIFT_INSERT;
  if(!strcmp(buf,"foot")) return CHORD_CTRL_SHIFT_V;
  static const char *terms[]={"kitty","gnome-terminal","xfce4-terminal","alacritty","konsole","wezterm","ghostty","tilix","terminator","ptyxis","gnome-console","kgx","cool-retro-term",NULL};
  for(int t=0;terms[t];t++) if(strstr(buf,terms[t])) return CHORD_CTRL_SHIFT_V;
  return CHORD_CTRL_V;
}
/* WM_CLASS of the focused window via XGetInputFocus (xdotool
 * getwindowfocus) + xprop -id WM_CLASS: needs no WM/EWMH support
 * (getactivewindow does). Returns malloc'd last quoted string. */
static char *focused_window_class(void){
  char *a[]={"xdotool","getwindowfocus",NULL};
  char *id=run_get_impl(a); if(!id) return NULL;
  size_t n=strlen(id); while(n>0&&isspace((unsigned char)id[n-1])) id[--n]=0;
  if(!*id){ free(id); return NULL; }
  char *b[]={"xprop","-id",id,"WM_CLASS",NULL};
  char *out=run_get_impl(b); free(id); if(!out) return NULL;
  char *last=strrchr(out,'"');
  if(last&&last!=out){ *last=0; char *prev=strrchr(out,'"');
    if(prev){ char *cls=xstrdup(prev+1); free(out); return cls; } }
  free(out); return NULL;
}
/* Focused-window class captured just before the panel shows (while
 * the user's app still has focus). Post-hide detection alone is racy:
 * WM-less sessions may not restore focus to the previous window. */
static char *g_focus_class_cache=NULL;
static int focused_chord(void){
  if(on_wayland()) return CHORD_CTRL_V;
  if(g_focus_class_cache) return classify_chord(g_focus_class_cache);
  /* Panel may still be focused right after hiding; wait until focus
   * settles on a non-panel window before classifying it. */
  for(int i=0;i<6;i++){
    char *cls=focused_window_class();
    if(cls){
      char buf[128]; size_t j; for(j=0;cls[j]&&j<sizeof(buf)-1;j++) buf[j]=tolower((unsigned char)cls[j]); buf[j]=0;
      if(!strstr(buf,"win-clip")){ int c=classify_chord(cls); free(cls); return c; }
      free(cls);
    }
    struct timespec ts={0,100*1000*1000}; nanosleep(&ts,NULL);
  }
  return CHORD_CTRL_V;
}
static const char *chord_key(int c){
  return c==CHORD_CTRL_SHIFT_V?"ctrl+shift+v":c==CHORD_SHIFT_INSERT?"shift+Insert":"ctrl+v";
}
/* Send ONE paste chord (instant whole-clipboard paste by the receiving
 * app) via the first tool that succeeds: ydotool (kernel uinput, works
 * on X11+Wayland incl. GNOME where wtype fails) -> wtype -> xdotool.
 * Symbolic chord syntax is what ydotool 0.1.x (Ubuntu 24.04) accepts. */
static bool send_paste_chord(const char *forced,const char *const *order,int norder){
  int chord=focused_chord(); const char *key=chord_key(chord);
  for(int i=0;i<norder;i++){
    const char *tool=(forced&&*forced)?forced:order[i];
    bool ok=false;
    if(!strcmp(tool,"ydotool")){ char *a[]={"ydotool","key","--delay","0",(char*)key,NULL}; ok=run_argv(a); }
    else if(!strcmp(tool,"wtype")){
      char *a1[]={"wtype","-M","ctrl","-k","v","-m","ctrl",NULL};
      char *a2[]={"wtype","-M","ctrl","-M","shift","-k","v","-m","shift","-m","ctrl",NULL};
      char *a3[]={"wtype","-M","shift","-k","Insert","-m","shift",NULL};
      ok=run_argv(chord==CHORD_CTRL_SHIFT_V?a2:chord==CHORD_SHIFT_INSERT?a3:a1);
    }
    else if(!strcmp(tool,"xdotool")){ char *a[]={"xdotool","key","--clearmodifiers",(char*)key,NULL}; ok=run_argv(a); }
    if(ok){ fprintf(stderr,"win-clip-history-lvgl: pasted instantly via %s (%s)\n",tool,key); fflush(stderr); return true; }
  }
  return false;
}
static bool clip_set(const char *text){
  if(on_wayland()){ char *a[]={"wl-copy",NULL}; return run_with_stdin(a,text); }
  bool ok=false;
  { char *a[]={"xclip","-selection","clipboard","-i",NULL}; ok=run_with_stdin(a,text); }
  if(!ok){ char *a[]={"xsel","--clipboard","--input",NULL}; ok=run_with_stdin(a,text); }
  if(ok){
    /* Mirror into PRIMARY too (best effort): xterm's Shift+Insert
     * paste reads PRIMARY, not CLIPBOARD; middle-click uses PRIMARY. */
    char *a[]={"xclip","-selection","primary","-i",NULL};
    if(!run_with_stdin(a,text)){ char *b[]={"xsel","--primary","--input",NULL}; run_with_stdin(b,text); }
  }
  return ok;
}
static int typing_delay_ms(const char *text){ size_t n=utf8_count(text); if(n<=300) return 5; if(n<=2000) return 2; return 0; }
static bool inject_text(const char *text){
  if(!text||!*text) return false;
  char delay[16]; snprintf(delay,sizeof delay,"%d",typing_delay_ms(text));
  const char *forced=getenv("WIN_CLIP_INJECT_TOOL");
  char fbuf[32]; if(forced){ size_t i; for(i=0;forced[i]&&i<31;i++) fbuf[i]=tolower((unsigned char)forced[i]); fbuf[i]=0; forced=fbuf; }
  const char *order_wl[]={"ydotool","wtype","xdotool"};
  const char *order_x[]={"ydotool","xdotool"};
  const char **order = (forced&&*forced)? NULL : (on_wayland()?order_wl:order_x);
  int norder = (forced&&*forced)?1:(on_wayland()?3:2);
  /* Instant paste chord first (clipboard already set by caller); fall
   * back to char-by-char typing only if every chord attempt fails.
   * WIN_CLIP_PASTE_METHOD=chord|type|auto overrides. */
  {
    const char *meth=getenv("WIN_CLIP_PASTE_METHOD"); char mbuf[32]; mbuf[0]=0;
    if(meth){ size_t i; for(i=0;meth[i]&&i<31;i++) mbuf[i]=tolower((unsigned char)meth[i]); mbuf[i]=0; }
    int m_type=!strcmp(mbuf,"type"), m_chord=!strcmp(mbuf,"chord");
    if(!m_type && send_paste_chord((forced&&*forced)?forced:NULL,order,norder)) return true;
    if(m_chord) return false;
  }
  for(int i=0;i<norder;i++){
    const char *tool = (forced&&*forced)?forced:order[i];
    bool ok=false;
    if(!strcmp(tool,"wtype")){ char *a[]={"wtype","-",NULL}; ok=run_with_stdin(a,text); }
    else if(!strcmp(tool,"ydotool")){ char *a[]={"ydotool","type","--key-delay",delay,"--file","-",NULL}; ok=run_with_stdin(a,text); }
    else if(!strcmp(tool,"xdotool")){ char *a[]={"xdotool","type","--clearmodifiers","--delay",delay,"--file","-",NULL}; ok=run_with_stdin(a,text); }
    else ok=false;
    if(ok) return true;
  }
  return false;
}
static void *inject_thread(void *arg){
  char *text=(char*)arg;
  struct timespec ts={0,180*1000*1000}; nanosleep(&ts,NULL);
  bool ok=inject_text(text);
  fprintf(stderr,"win-clip-history-lvgl: inject into focused app: %s (%zu chars)\n", ok?"ok":"FAILED (text is still on the clipboard — paste with Ctrl+V)", utf8_count(text));
  fflush(stderr); free(text); return NULL;
}
static void spawn_inject(const char *text){
  if(getenv("WIN_CLIP_NO_INJECT")) return;
  pthread_t th; char *dup=xstrdup(text);
  if(pthread_create(&th,NULL,inject_thread,dup)==0) pthread_detach(th); else free(dup);
}

/* ---------- UI globals ---------- */
static lv_display_t *g_disp=NULL;
static SDL_Window *g_sdl_win=NULL;
static lv_obj_t *g_panel=NULL,*g_header=NULL,*g_count_label=NULL,*g_clear_btn=NULL,*g_clear_label=NULL,*g_close_btn=NULL,*g_close_img=NULL;
static lv_obj_t *g_list=NULL,*g_sb_track=NULL,*g_sb_thumb=NULL,*g_sb_gutter=NULL;
static lv_timer_t *g_clear_timer=NULL,*g_watcher_timer=NULL,*g_wheel_timer=NULL;
static bool g_win_visible=false;
static bool g_sb_dragging=false,g_sb_hover=false;
static const lv_font_t *f_preview,*f_header,*f_meta,*f_btn_bold,*f_empty_title,*f_pos,*f_pos_bold;
static lv_style_t st_card, st_card_hover, st_card_selected;
static SDL_Cursor *g_grab_cursor=NULL;

typedef struct CardInfo {
  lv_obj_t *card,*viewport,*label,*meta_label,*pos_label;
  lv_obj_t *gutter,*track,*thumb,*trash_btn,*trash_img;
  int visible_index, entry_index;
  bool card_hovered, trash_hovered;
} CardInfo;
static CardInfo **g_cards=NULL; static int g_cards_count=0;

static SDL_Window *get_sdl_window(void){
  if(g_sdl_win) return g_sdl_win;
  void *dd=lv_display_get_driver_data(g_disp);
  if(dd) g_sdl_win=*(SDL_Window**)dd; /* lv_sdl_window_t { SDL_Window *window; ... } is first member in LVGL 9.2 */
  return g_sdl_win;
}
static bool chain_contains(lv_event_t *e,lv_obj_t *needle){
  lv_obj_t *o=lv_event_get_target(e);
  while(o){ if(o==needle) return true; o=lv_obj_get_parent(o); } return false;
}
static bool obj_chain_contains(lv_obj_t *target,lv_obj_t *needle){ lv_obj_t *o=target; while(o){ if(o==needle) return true; o=lv_obj_get_parent(o);} return false; }

/* forward decls */
static void refresh_ui(void);
static void show_panel(void);
static void hide_panel(void);
static void toggle_panel(void);
static void activate_visible(int visible_index);
static void delete_visible(int visible_index);
static void clear_all(void);
static void update_clear_ui(void);
static void update_outer_scrollbar(void);
static void update_card_scrollbar(CardInfo *info);
static void apply_card_selection(CardInfo *info);
static void set_selected(int idx);
static void scroll_selected_into_view(void);

static lv_obj_t *mk_clean(lv_obj_t *parent){
  lv_obj_t *o=lv_obj_create(parent); lv_obj_remove_style_all(o); return o;
}
static lv_obj_t *mk_label(lv_obj_t *parent,const char *txt,const lv_font_t *font,uint32_t color){
  lv_obj_t *l=lv_label_create(parent); lv_label_set_text(l,txt);
  lv_obj_set_style_text_font(l,font,0); lv_obj_set_style_text_color(l,lv_color_hex(color),0); return l;
}

/* ---------- window drag ---------- */
static Display *g_query_dpy=NULL;
static bool global_pointer(int *x,int *y){
  if(!g_query_dpy){ g_query_dpy=XOpenDisplay(NULL); if(!g_query_dpy) return false; }
  Window rootw=DefaultRootWindow(g_query_dpy); Window rr=0,cc=0; int rx=0,ry=0,wx=0,wy=0; unsigned int mask=0;
  if(XQueryPointer(g_query_dpy,rootw,&rr,&cc,&rx,&ry,&wx,&wy,&mask)){ *x=rx; *y=ry; return true; }
  return false;
}
static bool g_drag_active=false,g_drag_moved=false;
static int g_drag_start_gx=0,g_drag_start_gy=0,g_drag_start_wx=0,g_drag_start_wy=0;
static void drag_pressed_cb(lv_event_t *e){
  if(chain_contains(e,g_clear_btn)||chain_contains(e,g_close_btn)) return;
  if(g_drag_active) return;
  SDL_Window *w=get_sdl_window(); if(!w) return;
  int gx=0,gy=0; if(!global_pointer(&gx,&gy)) SDL_GetGlobalMouseState(&gx,&gy);
  /* fallback: window pos + indev point */
  lv_indev_t *indev=lv_event_get_indev(e);
  if((gx==0&&gy==0)&&indev){ lv_point_t pt; lv_indev_get_point(indev,&pt); int wx,wy; SDL_GetWindowPosition(w,&wx,&wy); gx=wx+pt.x; gy=wy+pt.y; }
  int wx=0,wy=0; SDL_GetWindowPosition(w,&wx,&wy);
  if(getenv("WIN_CLIP_DEBUG")) fprintf(stderr,"DBG drag PRESS gx=%d gy=%d wx=%d wy=%d target=%p clear=%p close=%p\n",gx,gy,wx,wy,(void*)lv_event_get_target(e),(void*)g_clear_btn,(void*)g_close_btn);
  g_drag_start_gx=gx; g_drag_start_gy=gy; g_drag_start_wx=wx; g_drag_start_wy=wy; g_drag_active=true; g_drag_moved=false;
}
static void drag_pressing_cb(lv_event_t *e){
  if(!g_drag_active) return;
  if(chain_contains(e,g_clear_btn)||chain_contains(e,g_close_btn)) return;
  SDL_Window *w=get_sdl_window(); if(!w) return;
  int gx=0,gy=0; if(!global_pointer(&gx,&gy)) SDL_GetGlobalMouseState(&gx,&gy);
  if(getenv("WIN_CLIP_DEBUG")) fprintf(stderr,"DBG drag PRESSING gx=%d gy=%d moved=%d\n",gx,gy,(int)g_drag_moved);
  if(gx==0&&gy==0){
    lv_indev_t *indev=lv_event_get_indev(e); if(!indev) return; lv_point_t pt; lv_indev_get_point(indev,&pt);
    int wx,wy; SDL_GetWindowPosition(w,&wx,&wy); gx=wx+pt.x; gy=wy+pt.y;
    /* fallback feedback: use delta from last window-relative point */
    static int last_rx=0,last_ry=0; static bool have_last=false;
    if(have_last){ int dx=pt.x-last_rx, dy=pt.y-last_ry; if(abs(dx)+abs(dy)>=1){ if(!g_drag_moved&&(abs(pt.x-g_drag_start_gx)==0)){} g_drag_moved=true; SDL_GetWindowPosition(w,&wx,&wy); SDL_SetWindowPosition(w,wx+dx,wy+dy); } }
    last_rx=pt.x; last_ry=pt.y; have_last=true; return;
  }
  int dx=gx-g_drag_start_gx, dy=gy-g_drag_start_gy;
  if(!g_drag_moved && abs(dx)+abs(dy)<3) return;
  g_drag_moved=true;
  SDL_SetWindowPosition(w,g_drag_start_wx+dx,g_drag_start_wy+dy);
}
static void drag_released_cb(lv_event_t *e){ (void)e; g_drag_active=false; g_drag_moved=false; }
static void header_hover_cb(lv_event_t *e){
  lv_event_code_t code=lv_event_get_code(e);
  SDL_Window *w=get_sdl_window(); if(!w) return;
  if(code==LV_EVENT_HOVER_OVER){ if(!g_grab_cursor) g_grab_cursor=SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_SIZEALL); if(g_grab_cursor) SDL_SetCursor(g_grab_cursor); }
  else if(code==LV_EVENT_HOVER_LEAVE){ SDL_SetCursor(NULL); }
}
static void attach_drag(lv_obj_t *o){
  lv_obj_add_event_cb(o,drag_pressed_cb,LV_EVENT_PRESSED,NULL);
  lv_obj_add_event_cb(o,drag_pressing_cb,LV_EVENT_PRESSING,NULL);
  lv_obj_add_event_cb(o,drag_released_cb,LV_EVENT_RELEASED,NULL);
}

/* ---------- clear / buttons ---------- */
static void clear_timer_cb(lv_timer_t *t){ (void)t; if(g_clear_armed){ g_clear_armed=false; update_clear_ui(); } }
static void update_clear_ui(void){
  if(!g_clear_btn) return;
  bool empty=(g_count==0);
  if(g_clear_armed){
    lv_label_set_text(g_clear_label,"Confirm clear?");
    lv_obj_set_width(g_clear_btn,134); lv_obj_set_x(g_clear_btn,0);
    lv_obj_set_style_bg_color(g_clear_btn,lv_color_hex(COL_CARD_SEL),0);
    lv_obj_set_style_bg_opa(g_clear_btn,LV_OPA_COVER,0);
    lv_obj_set_style_border_width(g_clear_btn,1,0);
    lv_obj_set_style_border_color(g_clear_btn,lv_color_hex(COL_SEL_BORD),0);
    lv_obj_set_style_border_opa(g_clear_btn,LV_OPA_COVER,0);
    lv_obj_set_style_text_color(g_clear_label,lv_color_hex(COL_WHITE),0);
    lv_obj_set_style_text_font(g_clear_label,f_btn_bold,0);
    lv_obj_set_style_opa(g_clear_btn,LV_OPA_COVER,0);
    if(g_clear_timer){ lv_timer_reset(g_clear_timer); lv_timer_resume(g_clear_timer); }
  } else {
    lv_label_set_text(g_clear_label,"Clear all");
    lv_obj_set_width(g_clear_btn,86); lv_obj_set_x(g_clear_btn,48);
    lv_obj_set_style_bg_opa(g_clear_btn,LV_OPA_TRANSP,0);
    lv_obj_set_style_border_width(g_clear_btn,1,0);
    lv_obj_set_style_border_opa(g_clear_btn,LV_OPA_TRANSP,0);
    lv_obj_set_style_text_color(g_clear_label,lv_color_hex(COL_META),0);
    lv_obj_set_style_text_font(g_clear_label,f_meta,0);
    lv_obj_set_style_opa(g_clear_btn,empty?LV_OPA_30:LV_OPA_COVER,0);
    if(g_clear_timer) lv_timer_pause(g_clear_timer);
  }
  if(g_header) lv_obj_update_layout(g_header);
  if(getenv("WIN_CLIP_DEBUG")){ lv_area_t ba,la,ra; lv_obj_get_coords(g_clear_btn,&ba); lv_obj_get_coords(g_clear_label,&la); lv_obj_get_coords(lv_obj_get_parent(g_clear_btn),&ra); fprintf(stderr,"DBG clear_ui armed=%d btn=%d..%d label=%d..%d right=%d..%d label_text=%s\n",(int)g_clear_armed,(int)ba.x1,(int)ba.x2,(int)la.x1,(int)la.x2,(int)ra.x1,(int)ra.x2,lv_label_get_text(g_clear_label)); }
}
static void disarm_clear(void){ if(g_clear_armed){ g_clear_armed=false; update_clear_ui(); } }
static void clear_btn_cb(lv_event_t *e){
  if(lv_event_get_code(e)!=LV_EVENT_CLICKED) return;
  lv_event_stop_bubbling(e);
  if(g_count==0) return;
  if(g_clear_armed){ g_clear_armed=false; clear_all(); }
  else { g_clear_armed=true; update_clear_ui(); }
}
static void clear_hover_cb(lv_event_t *e){
  lv_event_code_t c=lv_event_get_code(e);
  if(c==LV_EVENT_HOVER_OVER){
    if(!g_clear_armed&&g_count>0){ lv_obj_set_style_bg_color(g_clear_btn,lv_color_hex(COL_CARD_HOV),0); lv_obj_set_style_bg_opa(g_clear_btn,LV_OPA_COVER,0); lv_obj_set_style_text_color(g_clear_label,lv_color_hex(COL_TEXT2),0); }
  } else if(c==LV_EVENT_HOVER_LEAVE){
    if(!g_clear_armed){ lv_obj_set_style_bg_opa(g_clear_btn,LV_OPA_TRANSP,0); lv_obj_set_style_text_color(g_clear_label,lv_color_hex(COL_META),0); }
  }
}
static void close_btn_cb(lv_event_t *e){ if(lv_event_get_code(e)!=LV_EVENT_CLICKED) return; lv_event_stop_bubbling(e); hide_panel(); }
static void close_hover_cb(lv_event_t *e){
  lv_event_code_t c=lv_event_get_code(e);
  if(c==LV_EVENT_HOVER_OVER){ lv_obj_set_style_bg_color(g_close_btn,lv_color_hex(COL_CARD_HOV),0); lv_obj_set_style_bg_opa(g_close_btn,LV_OPA_COVER,0); lv_obj_set_style_image_recolor(g_close_img,lv_color_hex(COL_WHITE),0); }
  else if(c==LV_EVENT_HOVER_LEAVE){ lv_obj_set_style_bg_opa(g_close_btn,LV_OPA_TRANSP,0); lv_obj_set_style_image_recolor(g_close_img,lv_color_hex(COL_META),0); }
}

/* ---------- scrollbars ---------- */
static void set_thumb_color(void){ if(g_sb_thumb) lv_obj_set_style_bg_color(g_sb_thumb,lv_color_hex((g_sb_dragging||g_sb_hover)?COL_THUMB_HI:COL_THUMB),0); }
static void update_outer_scrollbar(void){
  if(!g_list||!g_sb_track||!g_sb_thumb) return;
  if(g_sb_gutter){ int32_t gh=lv_obj_get_height(g_sb_gutter); if(gh>16&&lv_obj_get_height(g_sb_track)!=gh-8) lv_obj_set_height(g_sb_track,gh-8); }
  int32_t track_h=lv_obj_get_height(g_sb_track);
  int32_t visible_h=lv_obj_get_height(g_list);
  int32_t max_scroll=lv_obj_get_scroll_top(g_list)+lv_obj_get_scroll_bottom(g_list);
  if(track_h<=8||visible_h<=0){ lv_obj_add_flag(g_sb_track,LV_OBJ_FLAG_HIDDEN); return; }
  if(max_scroll<=0){ lv_obj_add_flag(g_sb_track,LV_OBJ_FLAG_HIDDEN); return; }
  lv_obj_remove_flag(g_sb_track,LV_OBJ_FLAG_HIDDEN);
  int32_t total=visible_h+max_scroll;
  int32_t thumb_h=(int32_t)((int64_t)track_h*visible_h/total);
  if(thumb_h<30) thumb_h=30; if(thumb_h>track_h) thumb_h=track_h;
  int32_t y=0;
  if(max_scroll>0&&track_h>thumb_h) y=(int32_t)((int64_t)(track_h-thumb_h)*lv_obj_get_scroll_top(g_list)/max_scroll);
  lv_obj_set_height(g_sb_thumb,thumb_h); lv_obj_set_y(g_sb_thumb,y);
  set_thumb_color();
}
static void list_scroll_cb(lv_event_t *e){ (void)e; update_outer_scrollbar(); }
static void sb_gutter_cb(lv_event_t *e){
  lv_event_code_t c=lv_event_get_code(e);
  if(c==LV_EVENT_RELEASED){ g_sb_dragging=false; set_thumb_color(); return; }
  if(c==LV_EVENT_HOVER_OVER){ g_sb_hover=true; set_thumb_color(); }
  else if(c==LV_EVENT_HOVER_LEAVE){ g_sb_hover=false; set_thumb_color(); }
  if(c!=LV_EVENT_PRESSED&&c!=LV_EVENT_PRESSING) return;
  g_sb_dragging=true; set_thumb_color();
  lv_indev_t *indev=lv_event_get_indev(e); if(!indev||!g_sb_track) return;
  lv_point_t pt; lv_indev_get_point(indev,&pt);
  lv_area_t ta; lv_obj_get_coords(g_sb_track,&ta);
  int32_t track_h=ta.y2-ta.y1+1; if(track_h<=0) return;
  int32_t max_scroll=lv_obj_get_scroll_top(g_list)+lv_obj_get_scroll_bottom(g_list); if(max_scroll<=0) return;
  /* centre thumb on pointer like Rust: ratio uses pointer position in track */
  int32_t thumb_h=lv_obj_get_height(g_sb_thumb);
  int32_t rel=(pt.y-ta.y1)-thumb_h/2;
  float ratio=(float)rel/(float)(track_h-thumb_h>0?track_h-thumb_h:1);
  if(ratio<0) ratio=0; if(ratio>1) ratio=1;
  lv_obj_scroll_to_y(g_list,(int32_t)(ratio*max_scroll),LV_ANIM_OFF);
  update_outer_scrollbar();
}
static void update_card_scrollbar(CardInfo *info){
  if(!info||!info->viewport||!info->thumb||!info->track) return;
  int32_t track_h=lv_obj_get_height(info->track);
  int32_t visible_h=lv_obj_get_height(info->viewport);
  int32_t max_scroll=lv_obj_get_scroll_top(info->viewport)+lv_obj_get_scroll_bottom(info->viewport);
  if(track_h<=0||visible_h<=0||max_scroll<=0){ lv_obj_add_flag(info->thumb,LV_OBJ_FLAG_HIDDEN); lv_obj_add_flag(info->track,LV_OBJ_FLAG_HIDDEN); return; }
  lv_obj_remove_flag(info->track,LV_OBJ_FLAG_HIDDEN); lv_obj_remove_flag(info->thumb,LV_OBJ_FLAG_HIDDEN);
  int32_t total=visible_h+max_scroll;
  int32_t thumb_h=(int32_t)((int64_t)track_h*visible_h/total);
  if(thumb_h<12) thumb_h=12; if(thumb_h>track_h) thumb_h=track_h;
  int32_t y=0; if(max_scroll>0&&track_h>thumb_h) y=(int32_t)((int64_t)(track_h-thumb_h)*lv_obj_get_scroll_top(info->viewport)/max_scroll);
  lv_obj_set_height(info->thumb,thumb_h); lv_obj_set_y(info->thumb,y);
  bool sel=(info->visible_index==g_selected);
  lv_obj_set_style_bg_color(info->thumb,lv_color_hex(sel?COL_META:COL_THUMB),0);
  lv_obj_set_style_bg_opa(info->thumb,sel?LV_OPA_90:LV_OPA_70,0);
}
static void viewport_scroll_cb(lv_event_t *e){ CardInfo *info=lv_event_get_user_data(e); update_card_scrollbar(info); }
static void card_gutter_cb(lv_event_t *e){
  lv_event_code_t c=lv_event_get_code(e);
  if(c!=LV_EVENT_PRESSED&&c!=LV_EVENT_PRESSING) return;
  CardInfo *info=lv_event_get_user_data(e); if(!info||!info->viewport) return;
  lv_indev_t *indev=lv_event_get_indev(e); if(!indev) return;
  lv_point_t pt; lv_indev_get_point(indev,&pt);
  lv_area_t ta; lv_obj_get_coords(info->track,&ta);
  int32_t track_h=ta.y2-ta.y1+1; if(track_h<=0) return;
  int32_t max_scroll=lv_obj_get_scroll_top(info->viewport)+lv_obj_get_scroll_bottom(info->viewport); if(max_scroll<=0) return;
  int32_t thumb_h=lv_obj_get_height(info->thumb);
  int32_t rel=(pt.y-ta.y1)-thumb_h/2;
  float ratio=(float)rel/(float)(track_h-thumb_h>0?track_h-thumb_h:1);
  if(ratio<0) ratio=0; if(ratio>1) ratio=1;
  lv_obj_scroll_to_y(info->viewport,(int32_t)(ratio*max_scroll),LV_ANIM_OFF);
  update_card_scrollbar(info);
}

/* ---------- cards ---------- */
static void update_trash_icon(CardInfo *info){
  if(!info||!info->trash_img) return;
  if(info->trash_hovered){
    lv_obj_set_style_image_recolor(info->trash_img,lv_color_hex(COL_WHITE),0);
    lv_obj_set_style_image_opa(info->trash_img,LV_OPA_COVER,0);
    if(info->trash_btn){ lv_obj_set_style_bg_color(info->trash_btn,lv_color_hex(COL_BORDER),0); lv_obj_set_style_bg_opa(info->trash_btn,LV_OPA_COVER,0); }
  } else {
    lv_obj_set_style_image_recolor(info->trash_img,lv_color_hex(COL_TEXT2),0);
    lv_obj_set_style_image_opa(info->trash_img,info->card_hovered?LV_OPA_COVER:LV_OPA_70,0);
    if(info->trash_btn) lv_obj_set_style_bg_opa(info->trash_btn,LV_OPA_TRANSP,0);
  }
}
static void trash_hover_cb(lv_event_t *e){
  CardInfo *info=lv_event_get_user_data(e); lv_event_code_t c=lv_event_get_code(e);
  if(c==LV_EVENT_HOVER_OVER) info->trash_hovered=true; else if(c==LV_EVENT_HOVER_LEAVE) info->trash_hovered=false;
  update_trash_icon(info);
}
static void card_hover_cb(lv_event_t *e){
  CardInfo *info=lv_event_get_user_data(e); lv_event_code_t c=lv_event_get_code(e);
  if(c==LV_EVENT_HOVER_OVER) info->card_hovered=true; else if(c==LV_EVENT_HOVER_LEAVE) info->card_hovered=false;
  update_trash_icon(info);
}
static void trash_clicked_cb(lv_event_t *e){
  if(lv_event_get_code(e)!=LV_EVENT_CLICKED) return;
  lv_event_stop_bubbling(e);
  CardInfo *info=lv_event_get_user_data(e);
  if(info) delete_visible(info->visible_index);
}
static void card_clicked_cb(lv_event_t *e){
  if(lv_event_get_code(e)!=LV_EVENT_CLICKED) return;
  CardInfo *info=lv_event_get_user_data(e); if(!info) return;
  lv_obj_t *t=lv_event_get_target(e);
  if(obj_chain_contains(t,info->trash_btn)) return;
  if(obj_chain_contains(t,info->gutter)) return;
  lv_event_stop_bubbling(e);
  g_selected=info->visible_index;
  activate_visible(info->visible_index);
}
static void apply_card_selection(CardInfo *info){
  bool sel=(info->visible_index==g_selected);
  lv_obj_remove_style(info->card,&st_card_selected,0);
  if(sel) lv_obj_add_style(info->card,&st_card_selected,0);
  if(info->pos_label){
    lv_label_set_text_fmt(info->pos_label,"#%d",info->visible_index+1);
    lv_obj_set_style_text_color(info->pos_label,lv_color_hex(sel?COL_TEXT2:COL_MUTED),0);
    lv_obj_set_style_text_font(info->pos_label,sel?f_pos_bold:f_pos,0);
  }
  update_card_scrollbar(info);
}
static void mark_bubble(lv_obj_t *o){
  uint32_t n=lv_obj_get_child_count(o);
  for(uint32_t i=0;i<n;i++){ lv_obj_t *ch=lv_obj_get_child(o,i); /* do not bubble button containers themselves */ 
    /* trash button: children bubble to it, button stops */
    lv_obj_add_flag(ch,LV_OBJ_FLAG_EVENT_BUBBLE);
    mark_bubble(ch);
  }
  /* undo bubble on buttons so events stop at them (clear handled elsewhere) */
  for(uint32_t i=0;i<n;i++){ lv_obj_t *ch=lv_obj_get_child(o,i); (void)ch; }
}
static CardInfo *build_card(int visible_index,int entry_index){
  Entry *en=&g_entries[entry_index];
  CardInfo *info=xmalloc(sizeof(CardInfo)); memset(info,0,sizeof *info);
  info->visible_index=visible_index; info->entry_index=entry_index;
  lv_obj_t *card=lv_obj_create(g_list); lv_obj_remove_style_all(card);
  lv_obj_set_width(card,lv_pct(100)); lv_obj_set_height(card,136);
  lv_obj_add_style(card,&st_card,0); lv_obj_add_style(card,&st_card_hover,LV_STATE_HOVERED);
  lv_obj_set_style_clip_corner(card,true,0);
  lv_obj_set_flex_flow(card,LV_FLEX_FLOW_ROW);
  lv_obj_set_style_pad_left(card,14,0); lv_obj_set_style_pad_right(card,14,0);
  lv_obj_set_style_pad_top(card,10,0); lv_obj_set_style_pad_bottom(card,10,0);
  lv_obj_set_style_pad_column(card,10,0);
  lv_obj_add_flag(card,LV_OBJ_FLAG_CLICKABLE);
  info->card=card;
  lv_obj_add_event_cb(card,card_clicked_cb,LV_EVENT_CLICKED,info);
  lv_obj_add_event_cb(card,card_hover_cb,LV_EVENT_HOVER_OVER,info);
  lv_obj_add_event_cb(card,card_hover_cb,LV_EVENT_HOVER_LEAVE,info);

  /* text column */
  lv_obj_t *col=mk_clean(card);
  lv_obj_set_flex_flow(col,LV_FLEX_FLOW_COLUMN); lv_obj_set_style_pad_row(col,6,0);
  lv_obj_set_flex_grow(col,1); lv_obj_set_height(col,92+6+20);
  /* viewport */
  lv_obj_t *vp=mk_clean(col);
  lv_obj_add_flag(vp,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_clear_flag(vp,LV_OBJ_FLAG_SCROLLABLE|LV_OBJ_FLAG_SCROLL_ELASTIC|LV_OBJ_FLAG_SCROLL_MOMENTUM|LV_OBJ_FLAG_SCROLL_CHAIN_VER|LV_OBJ_FLAG_SCROLL_CHAIN_HOR);
  lv_obj_add_flag(vp,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_scroll_dir(vp,LV_DIR_VER); lv_obj_set_scrollbar_mode(vp,LV_SCROLLBAR_MODE_OFF);
  lv_obj_set_width(vp,lv_pct(100)); lv_obj_set_height(vp,92);
  lv_obj_set_user_data(vp,info);
  lv_obj_add_event_cb(vp,viewport_scroll_cb,LV_EVENT_SCROLL,info);
  info->viewport=vp;
  /* label (cap display at 100k bytes, backtrack split utf8) */
  size_t tlen=strlen(en->text); size_t show=tlen>100000?100000:tlen;
  while(show>0&&show<tlen&&(((unsigned char)en->text[show])&0xC0)==0x80) show--;
  char *disp_text=xmalloc(show+1); memcpy(disp_text,en->text,show); disp_text[show]=0;
  lv_obj_t *lab=lv_label_create(vp); lv_label_set_text(lab,disp_text); free(disp_text);
  lv_obj_set_width(lab,lv_pct(100)); lv_label_set_long_mode(lab,LV_LABEL_LONG_WRAP);
  lv_obj_set_style_text_font(lab,f_preview,0); lv_obj_set_style_text_color(lab,lv_color_hex(COL_WHITE),0);
  lv_obj_set_style_text_line_space(lab,0,0);
  info->label=lab;
  /* meta row */
  lv_obj_t *meta=mk_clean(col); lv_obj_set_flex_flow(meta,LV_FLEX_FLOW_ROW); lv_obj_set_style_pad_column(meta,8,0);
  lv_obj_set_height(meta,20); lv_obj_set_width(meta,lv_pct(100));
  char tbuf[64]; format_time_str(en->ts,tbuf,sizeof tbuf);
  char mbuf[256]; snprintf(mbuf,sizeof mbuf,"%s  %zu chars",tbuf,utf8_count(en->text));
  info->meta_label=mk_label(meta,mbuf,f_meta,COL_META);
  info->pos_label=mk_label(meta,"#1",f_pos,COL_MUTED);

  /* per-card scrollbar gutter (10px, between text and delete) */
  lv_obj_t *gut=mk_clean(card); lv_obj_set_width(gut,10); lv_obj_set_height(gut,92); info->gutter=gut;
  lv_obj_t *trk=mk_clean(gut); lv_obj_set_width(trk,4); lv_obj_set_height(trk,88); lv_obj_set_x(trk,3); lv_obj_set_y(trk,2);
  lv_obj_set_style_bg_color(trk,lv_color_hex(COL_TRACK),0); lv_obj_set_style_bg_opa(trk,LV_OPA_COVER,0); lv_obj_set_style_radius(trk,2,0);
  info->track=trk;
  lv_obj_t *thb=mk_clean(trk); lv_obj_set_width(thb,4); lv_obj_set_height(thb,12); lv_obj_set_x(thb,0); lv_obj_set_y(thb,0);
  lv_obj_set_style_bg_color(thb,lv_color_hex(COL_THUMB),0); lv_obj_set_style_bg_opa(thb,LV_OPA_70,0); lv_obj_set_style_radius(thb,2,0);
  info->thumb=thb;
  lv_obj_add_event_cb(gut,card_gutter_cb,LV_EVENT_PRESSED,info);
  lv_obj_add_event_cb(gut,card_gutter_cb,LV_EVENT_PRESSING,info);
  lv_obj_add_event_cb(trk,card_gutter_cb,LV_EVENT_PRESSED,info);
  lv_obj_add_event_cb(trk,card_gutter_cb,LV_EVENT_PRESSING,info);
  lv_obj_add_event_cb(thb,card_gutter_cb,LV_EVENT_PRESSED,info);
  lv_obj_add_event_cb(thb,card_gutter_cb,LV_EVENT_PRESSING,info);

  /* delete button */
  lv_obj_t *btn=mk_clean(card); lv_obj_set_width(btn,34); lv_obj_set_height(btn,34);
  lv_obj_set_style_radius(btn,17,0); lv_obj_set_style_bg_opa(btn,LV_OPA_TRANSP,0);
  lv_obj_add_flag(btn,LV_OBJ_FLAG_CLICKABLE);
  info->trash_btn=btn;
  lv_obj_t *img=lv_image_create(btn); lv_image_set_src(img,&icon_delete); lv_image_set_scale(img,69);
  lv_obj_set_width(img,26); lv_obj_set_height(img,26); lv_obj_align(img,LV_ALIGN_CENTER,0,0);
  lv_obj_set_style_image_recolor(img,lv_color_hex(COL_TEXT2),0);
  lv_obj_set_style_image_recolor_opa(img,LV_OPA_COVER,0);
  lv_obj_set_style_image_opa(img,LV_OPA_70,0);
  info->trash_img=img;
  lv_obj_add_event_cb(btn,trash_clicked_cb,LV_EVENT_CLICKED,info);
  lv_obj_add_event_cb(btn,trash_hover_cb,LV_EVENT_HOVER_OVER,info);
  lv_obj_add_event_cb(btn,trash_hover_cb,LV_EVENT_HOVER_LEAVE,info);

  /* bubbling: descendants -> card; remove bubble from trash_btn & per-card gutter pieces handled by guards */
  mark_bubble(card);
  lv_obj_clear_flag(btn,LV_OBJ_FLAG_EVENT_BUBBLE);
  lv_obj_clear_flag(gut,LV_OBJ_FLAG_EVENT_BUBBLE);
  apply_card_selection(info);
  return info;
}
static void free_cards(void){ for(int i=0;i<g_cards_count;i++) free(g_cards[i]); free(g_cards); g_cards=NULL; g_cards_count=0; }

static void refresh_ui(void){
  compute_visible();
  if(g_visible_count==0) g_selected=0;
  else if(g_selected<0) g_selected=0;
  else if(g_selected>=g_visible_count) g_selected=g_visible_count-1;
  if(g_count_label){ char b[64]; snprintf(b,sizeof b,"%d / 50",g_count); lv_label_set_text(g_count_label,b); }
  /* tear down old cards first (their structs), then clean list */
  free_cards();
  if(g_list) lv_obj_clean(g_list);
  if(!g_list) return;
  if(g_visible_count==0){
    lv_obj_t *empty=mk_clean(g_list);
    lv_obj_set_width(empty,lv_pct(100)); lv_obj_set_height(empty,lv_pct(100));
    lv_obj_set_flex_flow(empty,LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(empty,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(empty,10,0); lv_obj_set_style_pad_all(empty,24,0);
    bool filtering=(g_filter_len>0);
    lv_obj_t *t=mk_label(empty,filtering?"No matches":"Nothing copied yet",f_empty_title,COL_TEXT2);
    lv_obj_set_width(t,lv_pct(100)); lv_obj_set_style_text_align(t,LV_TEXT_ALIGN_CENTER,0);
    char sub[1200];
    if(filtering) snprintf(sub,sizeof sub,"No entries match \"%s\".",g_filter);
    else snprintf(sub,sizeof sub,"Copy text and it will appear here.");
    lv_obj_t *s=mk_label(empty,sub,f_meta,COL_MUTED);
    lv_obj_set_width(s,lv_pct(100)); lv_obj_set_style_text_align(s,LV_TEXT_ALIGN_CENTER,0); lv_label_set_long_mode(s,LV_LABEL_LONG_WRAP);
  } else {
    g_cards=xmalloc(sizeof(CardInfo*)*(size_t)g_visible_count);
    for(int i=0;i<g_visible_count;i++) g_cards[i]=build_card(i,g_visible[i]);
    g_cards_count=g_visible_count;
  }
  lv_obj_update_layout(g_list);
  if(getenv("WIN_CLIP_DEBUG")&&g_count_label){ lv_area_t a; lv_obj_get_coords(g_count_label,&a); lv_obj_t *lp=lv_obj_get_parent(g_count_label); lv_area_t pa; lv_obj_get_coords(lp,&pa); lv_area_t hd; lv_obj_get_coords(g_header,&hd); fprintf(stderr,"DBG count abs=%d,%d parentabs=%d,%d pw=%d ph=%d headerabs=%d,%d hw=%d hh=%d text='%s'\n",(int)a.x1,(int)a.y1,(int)pa.x1,(int)pa.y1,(int)lv_obj_get_width(lp),(int)lv_obj_get_height(lp),(int)hd.x1,(int)hd.y1,(int)lv_obj_get_width(g_header),(int)lv_obj_get_height(g_header),lv_label_get_text(g_count_label)); }
  for(int i=0;i<g_cards_count;i++) update_card_scrollbar(g_cards[i]);
  /* restore list scroll to selected/top after rebuild */
  if(g_cards_count>0&&g_selected>0&&g_selected<g_cards_count) lv_obj_scroll_to_view(g_cards[g_selected]->card,LV_ANIM_OFF);
  else if(g_list) lv_obj_scroll_to_y(g_list,0,LV_ANIM_OFF);
  update_outer_scrollbar();
  update_clear_ui();
}

/* ---------- selection / activation ---------- */
static void scroll_selected_into_view(void){
  if(!g_list||g_cards_count==0) return;
  lv_obj_update_layout(g_list);
  if(g_selected>=0&&g_selected<g_cards_count) lv_obj_scroll_to_view(g_cards[g_selected]->card,LV_ANIM_OFF);
  update_outer_scrollbar();
}
static void set_selected(int idx){
  compute_visible();
  if(g_visible_count==0){ g_selected=0; return; }
  if(idx<0) idx=0; if(idx>g_visible_count-1) idx=g_visible_count-1;
  g_selected=idx;
  for(int i=0;i<g_cards_count;i++) apply_card_selection(g_cards[i]);
  scroll_selected_into_view();
}
static void activate_visible(int visible_index){
  compute_visible();
  if(visible_index<0||visible_index>=g_visible_count) return;
  int entry_idx=g_visible[visible_index];
  char *text=xstrdup(g_entries[entry_idx].text);
  free(g_last_seen); g_last_seen=xstrdup(text);
  history_push(text);
  if(!clip_set(text)) fprintf(stderr,"win-clip-history-lvgl: WARNING could not write selected entry to clipboard\n");
  hide_panel();
  spawn_inject(text);
  free(text);
}
static void delete_visible(int visible_index){
  fprintf(stderr,"win-clip-history-lvgl: delete_visible idx=%d\n",visible_index);
  compute_visible();
  if(visible_index<0||visible_index>=g_visible_count) return;
  int entry_idx=g_visible[visible_index];
  history_remove_at(entry_idx);
  disarm_clear();
  refresh_ui();
}
static void clear_all(void){
  history_clear();
  g_filter[0]=0; g_filter_len=0; g_selected=0; g_clear_armed=false;
  refresh_ui();
}
static void show_panel(void){
  g_filter[0]=0; g_filter_len=0; g_selected=0; g_clear_armed=false;
  /* Capture target app's window class before we take focus. */
  if(!on_wayland()){
    char *cls=focused_window_class();
    if(cls){
      char buf[128]; size_t j; for(j=0;cls[j]&&j<sizeof(buf)-1;j++) buf[j]=tolower((unsigned char)cls[j]); buf[j]=0;
      if(!strstr(buf,"win-clip")){ free(g_focus_class_cache); g_focus_class_cache=cls; cls=NULL; }
      free(cls);
    }
  }
  refresh_ui();
  SDL_Window *w=get_sdl_window();
  if(w){ SDL_ShowWindow(w); SDL_RaiseWindow(w); }
  g_win_visible=true;
  if(g_panel){ extern lv_group_t *g_group; if(g_group) lv_group_focus_obj(g_panel); }
  update_clear_ui();
}
static void hide_panel(void){
  if(g_clear_timer&&g_clear_armed){ g_clear_armed=false; update_clear_ui(); }
  SDL_Window *w=get_sdl_window(); if(w) SDL_HideWindow(w);
  g_win_visible=false;
}
static void toggle_panel(void){ if(g_win_visible) hide_panel(); else show_panel(); }
static void toggle_async(void *ud){ (void)ud; toggle_panel(); }
static void panel_key_cb(lv_event_t *e){
  if(lv_event_get_code(e)!=LV_EVENT_KEY) return;
  if(!g_win_visible) return;
  disarm_clear();
  uint32_t key=lv_event_get_key(e);
  if(key==LV_KEY_DOWN){ if(g_selected<g_visible_count-1) set_selected(g_selected+1); else scroll_selected_into_view(); }
  else if(key==LV_KEY_UP){ if(g_selected>0) set_selected(g_selected-1); else scroll_selected_into_view(); }
  else if(key==LV_KEY_NEXT){ set_selected(g_selected+5); }
  else if(key==LV_KEY_PREV){ set_selected(g_selected-5); }
  else if(key==LV_KEY_ENTER){ if(g_visible_count>0) activate_visible(g_selected); }
  else if(key==LV_KEY_ESC){ hide_panel(); }
  else if(key==LV_KEY_BACKSPACE){
    if(g_filter_len>0){
      int i=g_filter_len-1;
      while(i>0&&(((unsigned char)g_filter[i])&0xC0)==0x80) i--;
      /* also drop lead byte at i */
      g_filter_len=i; g_filter[g_filter_len]=0; g_selected=0; refresh_ui();
    }
  }
  else if(key>=32){
    unsigned char b=(unsigned char)key;
    if(g_filter_len< (int)sizeof(g_filter)-1){ g_filter[g_filter_len++]=(char)b; g_filter[g_filter_len]=0; g_selected=0; refresh_ui(); }
  }
}
/* PgUp/PgDn arrive via SDL watch (LVGL keypad hijacks LV_KEY_NEXT/PREV for focus) */
static void page_action(bool down){ if(!g_win_visible) return; disarm_clear(); set_selected(g_selected+(down?5:-5)); }

/* ---------- watcher ---------- */
static void watcher_cb(lv_timer_t *t){
  (void)t; if(g_no_watcher) return;
  char *text=clip_get(); if(!text) return;
  if(is_blank(text)){ free(text); return; }
  if(g_last_seen&&!strcmp(g_last_seen,text)){ free(text); return; }
  free(g_last_seen); g_last_seen=xstrdup(text);
  bool changed=history_push(text); free(text);
  if(changed) refresh_ui();
}

/* ---------- SDL event watch: wheel + motion + PgUp/PgDn ---------- */
static volatile int g_wheel_pending=0;
static volatile int g_mouse_x=0,g_mouse_y=0;
static volatile bool g_mouse_valid=false;
static volatile int g_page_pending=0; /* +1 PgDn, -1 PgUp (counts) */
static int sdl_watch_cb(void *ud,SDL_Event *ev){
  (void)ud;
  if(ev->type==SDL_MOUSEMOTION){ g_mouse_x=ev->motion.x; g_mouse_y=ev->motion.y; g_mouse_valid=true; }
  else if(ev->type==SDL_MOUSEWHEEL){
    g_wheel_pending+=ev->wheel.y;
    int mx=0,my=0; SDL_GetMouseState(&mx,&my); g_mouse_x=mx; g_mouse_y=my; g_mouse_valid=true;
    if(getenv("WIN_CLIP_DEBUG")) fprintf(stderr,"DBG wheel y=%d mouse=%d,%d pending=%d\n",(int)ev->wheel.y,mx,my,(int)g_wheel_pending);
  }
  else if(ev->type==SDL_KEYDOWN){
    if(ev->key.keysym.sym==SDLK_PAGEDOWN) g_page_pending++;
    else if(ev->key.keysym.sym==SDLK_PAGEUP) g_page_pending--;
  }
  return 1;
}
static void wheel_timer_cb(lv_timer_t *t){
  (void)t;
  int pages=g_page_pending; g_page_pending=0;
  while(pages>0){ page_action(true); pages--; }
  while(pages<0){ page_action(false); pages++; }
  int wy=g_wheel_pending; g_wheel_pending=0;
  if(getenv("WIN_CLIP_DEBUG")&&wy) fprintf(stderr,"DBG wheel_proc wy=%d mouse=%d,%d valid=%d vis=%d\n",wy,(int)g_mouse_x,(int)g_mouse_y,(int)g_mouse_valid,(int)g_win_visible);
  if(!wy||!g_mouse_valid||!g_win_visible) return;
  lv_point_t pt={(int32_t)g_mouse_x,(int32_t)g_mouse_y};
  lv_obj_t *hit=lv_indev_search_obj(lv_screen_active(),&pt);
  if(!hit) return;
  int32_t dy=(int32_t)(wy*44); /* 2 lines per notch (22px pitch); lv_obj_scroll_by units: negative = wheel down */
  /* find viewport ancestor */
  lv_obj_t *vp=NULL; CardInfo *vinfo=NULL;
  for(lv_obj_t *o=hit;o;o=lv_obj_get_parent(o)){
    for(int i=0;i<g_cards_count;i++) if(g_cards[i]->viewport==o){ vp=o; vinfo=g_cards[i]; break; }
    if(vp) break;
  }
  if(getenv("WIN_CLIP_DEBUG")) fprintf(stderr,"DBG wheel hit=%p vp=%p dy=%d listscrolltop=%d\n",(void*)hit,(void*)vp,(int)dy,(int)lv_obj_get_scroll_top(g_list));
  if(vp){
    int32_t before=lv_obj_get_scroll_top(vp);
    lv_obj_scroll_by_bounded(vp,0,dy,LV_ANIM_OFF);
    int32_t after=lv_obj_get_scroll_top(vp);
    if(getenv("WIN_CLIP_DEBUG")) fprintf(stderr,"DBG wheel vp before=%d after=%d scrollbot=%d vp_h=%d\n",(int)before,(int)after,(int)lv_obj_get_scroll_bottom(vp),(int)lv_obj_get_height(vp));
    int32_t rem=dy+(after-before); /* convert: applied dy = -(after-before) in scroll_by units */
    if(rem) lv_obj_scroll_by_bounded(g_list,0,rem,LV_ANIM_OFF);
    update_card_scrollbar(vinfo); update_outer_scrollbar();
  } else {
    /* ignore wheel over outer gutter drag area / buttons: still scroll list unless over sb gutter */
    bool over_sb=false; for(lv_obj_t *o=hit;o;o=lv_obj_get_parent(o)) if(o==g_sb_gutter) over_sb=true;
    if(!over_sb){ lv_obj_scroll_by_bounded(g_list,0,dy,LV_ANIM_OFF); update_outer_scrollbar(); }
  }
}

/* ---------- single-instance socket ---------- */
lv_group_t *g_group=NULL;
static char *socket_path_str(void){
  const char *x=getenv("XDG_RUNTIME_DIR");
  SB s; sb_init(&s);
  if(x&&*x){ sb_puts(&s,x); sb_puts(&s,"/win-clip-history-lvgl.sock"); }
  else { char *d=data_dir_winclip(); sb_puts(&s,d); sb_puts(&s,"/app.sock"); free(d); }
  return s.buf;
}
static bool try_send_existing(const char *path,const char *cmd){
  int fd=socket(AF_UNIX,SOCK_STREAM,0); if(fd<0) return false;
  struct sockaddr_un addr; memset(&addr,0,sizeof addr); addr.sun_family=AF_UNIX;
  if(strlen(path)>=sizeof addr.sun_path){ close(fd); return false; }
  strcpy(addr.sun_path,path);
  struct timeval tv={2,0}; setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&tv,sizeof tv); setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&tv,sizeof tv);
  if(connect(fd,(struct sockaddr*)&addr,sizeof addr)!=0){ close(fd); return false; }
  char buf[64]; snprintf(buf,sizeof buf,"%s\n",cmd);
  ssize_t w=write(fd,buf,strlen(buf)); (void)w; close(fd); return true;
}
static void socket_cmd_cb(void *ud){
  char *cmd=(char*)ud;
  if(!strcmp(cmd,"show")) show_panel();
  else if(!strcmp(cmd,"hide")) hide_panel();
  else toggle_panel();
  free(cmd);
}
static void *socket_thread(void *arg){
  char *path=(char*)arg;
  int fd=socket(AF_UNIX,SOCK_STREAM,0); if(fd<0){ free(path); return NULL; }
  struct sockaddr_un addr; memset(&addr,0,sizeof addr); addr.sun_family=AF_UNIX;
  if(strlen(path)>=sizeof addr.sun_path){ close(fd); free(path); return NULL; }
  strcpy(addr.sun_path,path);
  if(bind(fd,(struct sockaddr*)&addr,sizeof addr)!=0){ fprintf(stderr,"win-clip-history-lvgl: cannot bind control socket %s: %s\n",path,strerror(errno)); close(fd); free(path); return NULL; }
  if(listen(fd,5)!=0){ close(fd); free(path); return NULL; }
  while(1){
    int c=accept(fd,NULL,NULL); if(c<0) continue;
    char buf[512]; ssize_t n=read(c,buf,sizeof buf-1);
    if(n>0){ buf[n]=0; char *save=NULL; char *line=strtok_r(buf,"\n",&save);
      while(line){ while(*line==' '||*line=='\t'||*line=='\r') line++; size_t l=strlen(line); while(l>0&&(line[l-1]==' '||line[l-1]=='\t'||line[l-1]=='\r')) line[--l]=0;
        if(*line) lv_async_call(socket_cmd_cb,xstrdup(line));
        line=strtok_r(NULL,"\n",&save); } }
    close(c);
  }
  return NULL;
}

/* ---------- Super+V hotkey (separate X11 connection) ---------- */
static volatile int g_grab_failed=0;
static int x_error_handler(Display *dpy,XErrorEvent *ev){ (void)dpy; if(ev->error_code==BadAccess) g_grab_failed=1; return 0; }
static void *hotkey_thread(void *arg){
  (void)arg;
  if(on_wayland()){ fprintf(stderr,"win-clip-history-lvgl: Wayland session — Super+V grab skipped. Bind `win-clip-history-lvgl --toggle` in your compositor. Continuing without hotkey.\n"); return NULL; }
  Display *dpy=XOpenDisplay(NULL);
  if(!dpy){ fprintf(stderr,"win-clip-history-lvgl: cannot connect to X11 for Super+V hotkey. Use `win-clip-history-lvgl --toggle` from a desktop shortcut. Continuing without hotkey.\n"); return NULL; }
  XSetErrorHandler(x_error_handler);
  int screen=DefaultScreen(dpy); Window root=RootWindow(dpy,screen);
  KeyCode keycode=XKeysymToKeycode(dpy,XK_v); if(!keycode) keycode=55;
  fprintf(stderr,"win-clip-history-lvgl: Super+V keycode=%u, grabbing on root window\n",(unsigned)keycode);
  unsigned int mods[]={Mod4Mask, Mod4Mask|LockMask, Mod4Mask|Mod2Mask, Mod4Mask|Mod2Mask|LockMask};
  for(int i=0;i<4;i++) XGrabKey(dpy,keycode,mods[i],root,False,GrabModeAsync,GrabModeAsync);
  XSync(dpy,0);
  if(g_grab_failed) fprintf(stderr,"win-clip-history-lvgl: WARNING Super+V could not be grabbed on X11 root (another app may own it, e.g. xfsettingsd on Xfce). Bind `win-clip-history-lvgl --toggle` in Mint Settings > Keyboard > Shortcuts — --toggle still works.\n");
  XEvent ev;
  while(1){
    XNextEvent(dpy,&ev);
    if(ev.type==KeyPress&&ev.xkey.keycode==keycode&&(ev.xkey.state&Mod4Mask)){
      lv_async_call(toggle_async,NULL);
    }
  }
  return NULL;
}

/* ---------- fonts ---------- */
static bool file_exists(const char *p){ return p&&access(p,F_OK)==0; }
static const lv_font_t *ft_font(const char *path,int size,int bold){
  if(!path) return NULL;
  lv_font_t *f=lv_freetype_font_create(path,LV_FREETYPE_FONT_RENDER_MODE_BITMAP,(uint32_t)size,bold?LV_FREETYPE_FONT_STYLE_BOLD:LV_FREETYPE_FONT_STYLE_NORMAL);
  return f;
}
static const char *pick_font(bool bold){
  static const char *reg[]={"/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf","/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf","/usr/share/fonts/TTF/DejaVuSans.ttf","/usr/share/fonts/truetype/ubuntu/Ubuntu-R.ttf","/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",NULL};
  static const char *bld[]={"/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf","/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf","/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf","/usr/share/fonts/truetype/ubuntu/Ubuntu-B.ttf","/usr/share/fonts/truetype/cantarell/Cantarell-Bold.otf","/usr/share/fonts/truetype/cantarell/Cantarell-Regular.otf",NULL};
  const char **list=bold?bld:reg;
  for(int i=0;list[i];i++) if(file_exists(list[i])) return list[i];
  return NULL;
}
static void init_fonts(void){
  const char *reg=pick_font(false), *bld=pick_font(true);
  f_preview=ft_font(reg,17,0); if(!f_preview) f_preview=&lv_font_montserrat_16;
  f_header=ft_font(bld,18,0); if(!f_header) f_header=ft_font(reg,18,1); if(!f_header) f_header=&lv_font_montserrat_16;
  f_meta=ft_font(reg,14,0); if(!f_meta) f_meta=&lv_font_montserrat_14;
  f_btn_bold=ft_font(bld,16,0); if(!f_btn_bold) f_btn_bold=ft_font(reg,16,1); if(!f_btn_bold) f_btn_bold=&lv_font_montserrat_16;
  f_empty_title=ft_font(bld,22,0); if(!f_empty_title) f_empty_title=ft_font(reg,22,1); if(!f_empty_title) f_empty_title=&lv_font_montserrat_16;
  f_pos=ft_font(reg,13,0); if(!f_pos) f_pos=&lv_font_montserrat_12;
  f_pos_bold=ft_font(bld,13,0); if(!f_pos_bold) f_pos_bold=ft_font(reg,13,1); if(!f_pos_bold) f_pos_bold=&lv_font_montserrat_12;
  if(!reg) fprintf(stderr,"win-clip-history-lvgl: no system TTF found, using LVGL Montserrat builtins\n");
}

/* ---------- build UI ---------- */
static void build_ui(void){
  lv_style_init(&st_card);
  lv_style_set_bg_color(&st_card,lv_color_hex(COL_CARD)); lv_style_set_bg_opa(&st_card,LV_OPA_COVER);
  lv_style_set_border_width(&st_card,1); lv_style_set_border_color(&st_card,lv_color_hex(COL_BORDER)); lv_style_set_border_opa(&st_card,LV_OPA_COVER);
  lv_style_set_radius(&st_card,12);
  lv_style_init(&st_card_hover);
  lv_style_set_bg_color(&st_card_hover,lv_color_hex(COL_CARD_HOV)); lv_style_set_bg_opa(&st_card_hover,LV_OPA_COVER);
  lv_style_init(&st_card_selected);
  lv_style_set_bg_color(&st_card_selected,lv_color_hex(COL_CARD_SEL)); lv_style_set_bg_opa(&st_card_selected,LV_OPA_COVER);
  lv_style_set_border_width(&st_card_selected,2); lv_style_set_border_color(&st_card_selected,lv_color_hex(COL_SEL_BORD)); lv_style_set_border_opa(&st_card_selected,LV_OPA_COVER);

  lv_obj_t *scr=lv_screen_active();
  lv_obj_set_style_bg_color(scr,lv_color_hex(COL_PANEL),0); lv_obj_set_style_bg_opa(scr,LV_OPA_COVER,0);
  lv_obj_set_style_pad_all(scr,0,0);

  lv_obj_t *panel=mk_clean(scr);
  lv_obj_set_width(panel,WIN_W); lv_obj_set_height(panel,WIN_H); lv_obj_set_x(panel,0); lv_obj_set_y(panel,0);
  lv_obj_set_style_bg_color(panel,lv_color_hex(COL_PANEL),0); lv_obj_set_style_bg_opa(panel,LV_OPA_COVER,0);
  lv_obj_set_style_border_width(panel,1,0); lv_obj_set_style_border_color(panel,lv_color_hex(COL_BORDER),0); lv_obj_set_style_border_opa(panel,LV_OPA_COVER,0);
  lv_obj_set_style_radius(panel,16,0); lv_obj_set_style_clip_corner(panel,true,0);
  lv_obj_set_style_pad_all(panel,16,0);
  lv_obj_set_flex_flow(panel,LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(panel,12,0);
  lv_obj_set_flex_align(panel,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_START);
  lv_obj_add_flag(panel,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_CLICK_FOCUSABLE);
  g_panel=panel;
  lv_obj_add_event_cb(panel,panel_key_cb,LV_EVENT_KEY,NULL);
  attach_drag(panel);

  /* header */
  lv_obj_t *hdr=mk_clean(panel);
  lv_obj_set_width(hdr,lv_pct(100)); lv_obj_set_height(hdr,36);
  lv_obj_set_flex_flow(hdr,LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(hdr,LV_FLEX_ALIGN_SPACE_BETWEEN,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
  g_header=hdr;
  attach_drag(hdr);
  lv_obj_add_event_cb(hdr,header_hover_cb,LV_EVENT_HOVER_OVER,NULL);
  lv_obj_add_event_cb(hdr,header_hover_cb,LV_EVENT_HOVER_LEAVE,NULL);

  lv_obj_t *left=mk_clean(hdr); lv_obj_set_flex_flow(left,LV_FLEX_FLOW_ROW); lv_obj_set_style_pad_column(left,12,0);
  lv_obj_set_width(left,LV_SIZE_CONTENT); lv_obj_set_height(left,36); lv_obj_add_flag(left,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  lv_obj_set_flex_align(left,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
  lv_obj_add_flag(left,LV_OBJ_FLAG_EVENT_BUBBLE);
  lv_obj_t *title=mk_label(left,"Clipboard History",f_header,COL_TEXT2);
  lv_obj_add_flag(title,LV_OBJ_FLAG_EVENT_BUBBLE);
  g_count_label=mk_label(left,"0 / 50",f_meta,COL_MUTED);
  lv_obj_add_flag(g_count_label,LV_OBJ_FLAG_EVENT_BUBBLE);

  lv_obj_t *right=mk_clean(hdr); /* fixed-width absolute layout: clear btn grows leftwards when armed */
  lv_obj_set_width(right,196); lv_obj_set_height(right,36);
  lv_obj_set_flex_align(right,LV_FLEX_ALIGN_END,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
  /* clear button */
  lv_obj_t *cbtn=mk_clean(right); lv_obj_set_height(cbtn,34); lv_obj_set_width(cbtn,106); lv_obj_set_x(cbtn,48); lv_obj_set_y(cbtn,1);
  lv_obj_set_style_radius(cbtn,8,0); lv_obj_set_style_pad_left(cbtn,9,0); lv_obj_set_style_pad_right(cbtn,9,0);
  lv_obj_set_style_bg_opa(cbtn,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(cbtn,1,0); lv_obj_set_style_border_opa(cbtn,LV_OPA_TRANSP,0);
  lv_obj_add_flag(cbtn,LV_OBJ_FLAG_CLICKABLE);
  g_clear_btn=cbtn;
  g_clear_label=mk_label(cbtn,"Clear all",f_meta,COL_META);
  lv_obj_add_flag(g_clear_label,LV_OBJ_FLAG_EVENT_BUBBLE);
  lv_obj_align(g_clear_label,LV_ALIGN_CENTER,0,0);
  lv_obj_add_event_cb(cbtn,clear_btn_cb,LV_EVENT_CLICKED,NULL);
  lv_obj_add_event_cb(cbtn,clear_hover_cb,LV_EVENT_HOVER_OVER,NULL);
  lv_obj_add_event_cb(cbtn,clear_hover_cb,LV_EVENT_HOVER_LEAVE,NULL);
  /* close button */
  lv_obj_t *xbtn=mk_clean(right); lv_obj_set_width(xbtn,34); lv_obj_set_height(xbtn,34); lv_obj_set_x(xbtn,162); lv_obj_set_y(xbtn,1);
  lv_obj_set_style_radius(xbtn,10,0); lv_obj_set_style_bg_opa(xbtn,LV_OPA_TRANSP,0);
  lv_obj_add_flag(xbtn,LV_OBJ_FLAG_CLICKABLE);
  g_close_btn=xbtn;
  lv_obj_t *ximg=lv_image_create(xbtn); lv_image_set_src(ximg,&icon_close); lv_image_set_scale(ximg,64);
  lv_obj_set_width(ximg,24); lv_obj_set_height(ximg,24); lv_obj_align(ximg,LV_ALIGN_CENTER,0,0);
  lv_obj_set_style_image_recolor(ximg,lv_color_hex(COL_META),0); lv_obj_set_style_image_recolor_opa(ximg,LV_OPA_COVER,0);
  g_close_img=ximg;
  lv_obj_add_flag(ximg,LV_OBJ_FLAG_EVENT_BUBBLE);
  lv_obj_add_event_cb(xbtn,close_btn_cb,LV_EVENT_CLICKED,NULL);
  lv_obj_add_event_cb(xbtn,close_hover_cb,LV_EVENT_HOVER_OVER,NULL);
  lv_obj_add_event_cb(xbtn,close_hover_cb,LV_EVENT_HOVER_LEAVE,NULL);

  /* list area: list + outer scrollbar gutter */
  lv_obj_t *row=mk_clean(panel); lv_obj_set_width(row,lv_pct(100)); lv_obj_set_flex_grow(row,1);
  lv_obj_set_flex_flow(row,LV_FLEX_FLOW_ROW); lv_obj_set_style_pad_column(row,4,0);
  lv_obj_set_flex_align(row,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_START);

  lv_obj_t *list=mk_clean(row);
  lv_obj_set_flex_grow(list,1); lv_obj_set_height(list,lv_pct(100));
  lv_obj_add_flag(list,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_clear_flag(list,LV_OBJ_FLAG_SCROLL_ELASTIC|LV_OBJ_FLAG_SCROLL_MOMENTUM);
  lv_obj_set_scroll_dir(list,LV_DIR_VER); lv_obj_set_scrollbar_mode(list,LV_SCROLLBAR_MODE_OFF);
  lv_obj_set_flex_flow(list,LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(list,8,0); lv_obj_set_style_pad_top(list,2,0); lv_obj_set_style_pad_bottom(list,2,0);
  lv_obj_set_style_pad_left(list,0,0); lv_obj_set_style_pad_right(list,0,0);
  lv_obj_set_style_bg_opa(list,LV_OPA_TRANSP,0);
  g_list=list;
  lv_obj_add_event_cb(list,list_scroll_cb,LV_EVENT_SCROLL,NULL);

  lv_obj_t *gut=mk_clean(row); lv_obj_set_width(gut,12); lv_obj_set_height(gut,lv_pct(100));
  lv_obj_add_flag(gut,LV_OBJ_FLAG_CLICKABLE);
  g_sb_gutter=gut;
  lv_obj_t *trk=mk_clean(gut); lv_obj_set_width(trk,6); lv_obj_set_height(trk,lv_obj_get_height(list)>16?lv_obj_get_height(list)-8:100);
  lv_obj_set_x(trk,3); lv_obj_set_y(trk,4);
  lv_obj_set_style_bg_color(trk,lv_color_hex(COL_TRACK),0); lv_obj_set_style_bg_opa(trk,LV_OPA_COVER,0); lv_obj_set_style_radius(trk,3,0);
  g_sb_track=trk;
  lv_obj_t *thb=mk_clean(trk); lv_obj_set_width(thb,6); lv_obj_set_height(thb,30); lv_obj_set_x(thb,0); lv_obj_set_y(thb,0);
  lv_obj_set_style_bg_color(thb,lv_color_hex(COL_THUMB),0); lv_obj_set_style_bg_opa(thb,LV_OPA_COVER,0); lv_obj_set_style_radius(thb,3,0);
  g_sb_thumb=thb;
  lv_obj_add_event_cb(gut,sb_gutter_cb,LV_EVENT_PRESSED,NULL);
  lv_obj_add_event_cb(gut,sb_gutter_cb,LV_EVENT_PRESSING,NULL);
  lv_obj_add_event_cb(gut,sb_gutter_cb,LV_EVENT_RELEASED,NULL);
  lv_obj_add_event_cb(gut,sb_gutter_cb,LV_EVENT_HOVER_OVER,NULL);
  lv_obj_add_event_cb(gut,sb_gutter_cb,LV_EVENT_HOVER_LEAVE,NULL);
  lv_obj_add_event_cb(trk,sb_gutter_cb,LV_EVENT_PRESSED,NULL);
  lv_obj_add_event_cb(trk,sb_gutter_cb,LV_EVENT_PRESSING,NULL);
  lv_obj_add_event_cb(trk,sb_gutter_cb,LV_EVENT_RELEASED,NULL);
  lv_obj_add_event_cb(thb,sb_gutter_cb,LV_EVENT_PRESSED,NULL);
  lv_obj_add_event_cb(thb,sb_gutter_cb,LV_EVENT_PRESSING,NULL);
  lv_obj_add_event_cb(thb,sb_gutter_cb,LV_EVENT_RELEASED,NULL);
  lv_obj_add_flag(trk,LV_OBJ_FLAG_EVENT_BUBBLE); lv_obj_add_flag(thb,LV_OBJ_FLAG_EVENT_BUBBLE);
}

/* ---------- main ---------- */
static void print_help(void){
  printf("win-clip-history-lvgl — Windows Win+V clipboard history for Linux (LVGL/C edition)\n\nUSAGE:\n  win-clip-history-lvgl            Run in background: watch clipboard + Super+V hotkey\n  win-clip-history-lvgl --show     Show the panel (or, if not running, start & show)\n  win-clip-history-lvgl --toggle   Toggle the panel via the running instance\n  win-clip-history-lvgl --hide     Hide the panel via the running instance\n  win-clip-history-lvgl --no-hotkey  Skip the X11 Super+V grab (for Wayland/tests)\n  win-clip-history-lvgl --no-watcher Skip clipboard polling\n  win-clip-history-lvgl --version\n  win-clip-history-lvgl --help\n\nSingle instance: the first process both watches the clipboard and listens\nfor Super+V / the control socket. Later invocations just send a command to\nthat process and exit.\n");
}
int main(int argc,char **argv){
  signal(SIGPIPE,SIG_IGN);
  bool want_show=false,want_toggle=false,want_hide=false,no_hotkey=false;
  for(int i=1;i<argc;i++){
    if(!strcmp(argv[i],"--help")||!strcmp(argv[i],"-h")){ print_help(); return 0; }
    if(!strcmp(argv[i],"--version")||!strcmp(argv[i],"-V")){ printf("win-clip-history-lvgl 0.1.0\n"); return 0; }
    else if(!strcmp(argv[i],"--show")) want_show=true;
    else if(!strcmp(argv[i],"--toggle")) want_toggle=true;
    else if(!strcmp(argv[i],"--hide")) want_hide=true;
    else if(!strcmp(argv[i],"--no-hotkey")) no_hotkey=true;
    else if(!strcmp(argv[i],"--no-watcher")) g_no_watcher=true;
  }
  if(getenv("WIN_CLIP_NO_HOTKEY")) no_hotkey=true;
  if(getenv("WIN_CLIP_NO_WATCHER")) g_no_watcher=true;

  char *sock=socket_path_str();
  const char *command=want_hide?"hide":want_toggle?"toggle":want_show?"show":"toggle";
  if(try_send_existing(sock,command)){
    fprintf(stderr,"win-clip-history-lvgl: sent '%s' to running instance (%s)\n",command,sock);
    free(sock); return 0;
  }
  if(access(sock,F_OK)==0) unlink(sock);
  { char *d=dir_of(sock); mkdir_p(d); free(d); }

  compute_hist_path();
  history_load();
  fprintf(stderr,"win-clip-history-lvgl: %d entries loaded from %s\n",g_count,g_hist_path);
  if(!g_no_watcher){ char *cur=clip_get(); if(cur){ free(g_last_seen); g_last_seen=cur; } }

  lv_init();
  g_disp=lv_sdl_window_create(WIN_W,WIN_H);
  if(!g_disp){ fprintf(stderr,"win-clip-history-lvgl: failed to create SDL window\n"); return 1; }
  lv_sdl_window_set_title(g_disp,"Clipboard History");
  lv_sdl_window_set_resizeable(g_disp,false);
  get_sdl_window();
  if(g_sdl_win){ SDL_SetWindowBordered(g_sdl_win,SDL_FALSE); SDL_SetWindowAlwaysOnTop(g_sdl_win,SDL_TRUE); SDL_SetWindowResizable(g_sdl_win,SDL_FALSE); SDL_HideWindow(g_sdl_win); }

  if(getenv("WIN_CLIP_DEBUG")) fprintf(stderr,"DBG fonts...\n");
  init_fonts(); if(getenv("WIN_CLIP_DEBUG")) fprintf(stderr,"DBG build_ui...\n");
  build_ui(); if(getenv("WIN_CLIP_DEBUG")) fprintf(stderr,"DBG ui built panel=%p list=%p\n",(void*)g_panel,(void*)g_list);

  lv_indev_t *mouse=lv_sdl_mouse_create(); lv_indev_set_display(mouse,g_disp);
  lv_group_t *grp=lv_group_create(); g_group=grp; lv_group_set_default(grp);
  lv_group_add_obj(grp,g_panel); lv_group_focus_obj(g_panel);
  lv_indev_t *kb=lv_sdl_keyboard_create(); lv_indev_set_display(kb,g_disp); lv_indev_set_group(kb,grp);

  SDL_AddEventWatch(sdl_watch_cb,NULL);

  g_clear_timer=lv_timer_create(clear_timer_cb,3000,NULL); lv_timer_pause(g_clear_timer);
  g_watcher_timer=lv_timer_create(watcher_cb,500,NULL); if(g_no_watcher) lv_timer_pause(g_watcher_timer);
  g_wheel_timer=lv_timer_create(wheel_timer_cb,16,NULL);

  if(getenv("WIN_CLIP_DEBUG")) fprintf(stderr,"DBG refresh...\n");
  refresh_ui();
  if(getenv("WIN_CLIP_DEBUG")) fprintf(stderr,"DBG refreshed cards=%d list_h=%d panel=%dx%d\n",g_cards_count,(int)lv_obj_get_height(g_list),(int)lv_obj_get_width(g_panel),(int)lv_obj_get_height(g_panel));

  pthread_t th;
  char *sock2=xstrdup(sock);
  if(pthread_create(&th,NULL,socket_thread,sock2)==0) pthread_detach(th); else free(sock2);
  if(!no_hotkey){
    pthread_t ht; if(pthread_create(&ht,NULL,hotkey_thread,NULL)==0) pthread_detach(ht);
  } else fprintf(stderr,"win-clip-history-lvgl: hotkey disabled (--no-hotkey)\n");

  if(want_show) show_panel(); else { hide_panel(); }
  fprintf(stderr,"win-clip-history-lvgl: running. Press Super+V or run `win-clip-history-lvgl --toggle`.\n"); fflush(stderr);
  free(sock);
  while(1){ uint32_t ms=lv_timer_handler(); if(ms>5) ms=5; struct timespec ts={0,(long)ms*1000000}; nanosleep(&ts,NULL); }
  return 0;
}
