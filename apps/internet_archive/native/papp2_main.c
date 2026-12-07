/* Native PAPP2 Internet Archive app. Reuses the Archive screen and UI model
 * from Launcher UI; network, files, credentials and downloads use PAPP2 APIs.
 */
#define PAPP_APP_SIDE 1
#define PAX_APP_SIDE 1
#include "papp/papp.h"
#include "psram_app.h"
#include "pax_wifi_settings.h"
#include "pax_wifi_scan.h"
#include <stdarg.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#ifndef PAPP_APP_ID
#define PAPP_APP_ID "tool.internet_archive"
#endif
#ifndef PAPP_APP_NAME
#define PAPP_APP_NAME "Internet Archive"
#endif
PAPP_MANIFEST(.id=PAPP_APP_ID, .name=PAPP_APP_NAME,
              .version=PAPP_APP_VERSION, .main_stack=32768);
int app_entry(const internet_archive_services_t *services);

#define MAX_SOCKETS 8
#define FILE_BUFFER 4096

static papp_surface_t *s_surface;
static uint16_t *s_frame;
static int s_width=800, s_height=480;
static const papp_if_fs_t *s_fs;
static const papp_if_net_t *s_net;
static const papp_if_thrd_t *s_thread;
static papp_mutex_t *s_ui_lock;
static struct { papp_sock_t *sock; bool tls; } s_sockets[MAX_SOCKETS];
static char s_rom_path[256];
static bool s_wifi_connecting, s_wifi_failed;
static char s_wifi_target[33];
static pax_wifi_scan_status_t s_wifi_scan;
static papp_thread_t *s_archive_thread;
static papp_mutex_t *s_archive_mutex;
static pax_install_progress_t s_archive_progress;
static char s_archive_url[1024], s_archive_path[256];
static char s_archive_user[512], s_archive_sig[512];
static char s_archive_s3_access[96], s_archive_s3_secret[128];
#define ARCHIVE_S3_KEYS_FILE "/sd/config/internet_archive_s3.txt"

typedef struct {
  papp_file_t *file;
  uint8_t pseudo; /* 0 file, 1 Wi-Fi settings, 2 Wi-Fi scan */
  bool writing;
  size_t position, length;
  uint8_t data[sizeof(pax_wifi_scan_status_t)];
} native_file_t;

typedef struct { char *names; size_t length, position; } native_dir_t;
typedef struct { void (*fn)(void *); void *arg; } native_task_t;

static int service_log(const char *format, ...)
{
  va_list ap; va_start(ap, format);
  const papp_if_sys_t *sys=papp_if_sys();
  int result=sys&&sys->log_vprintf?sys->log_vprintf(format,ap):0;
  va_end(ap); return result;
}
static void service_delay(int ms){if(ms>0)papp_delay_ms((uint32_t)ms);}
static int64_t service_time(void){return papp_time_us();}
static void *service_alloc(size_t n){return papp_alloc(n,PAPP_MEM_LARGE,16);}
static void *service_calloc(size_t n,size_t size){if(size&&n>SIZE_MAX/size)return NULL;size_t bytes=n*size;void *p=service_alloc(bytes);if(p)memset(p,0,bytes);return p;}
static void *service_realloc(void *p,size_t n){return papp_realloc(p,n);}
static void service_free(void *p){papp_free(p);}
static void *service_caps_alloc(size_t n,uint32_t caps)
{
  uint32_t mapped=0;
  if(caps&PAX_MEM_CAP_SPIRAM)mapped|=PAPP_MEM_LARGE;
  if(caps&PAX_MEM_CAP_INTERNAL)mapped|=PAPP_MEM_FAST;
  if(caps&PAX_MEM_CAP_DMA)mapped|=PAPP_MEM_DMA;
  return papp_alloc(n,mapped,64);
}

static int ui_call_sync(pax_ui_call_fn_t fn,void *arg,uint32_t timeout_ms)
{
  (void)timeout_ms;
  if(papp_exit_requested())return -1;
  if(s_ui_lock)papp_mutex_lock(s_ui_lock);
  int result=fn?fn(arg):0;
  if(s_ui_lock)papp_mutex_unlock(s_ui_lock);
  return result;
}

static void display_get_size(int *w,int *h){if(w)*w=s_width;if(h)*h=s_height;}
static int display_set_canvas(int w,int h){return w==s_width&&h==s_height?0:-1;}
static void display_flush(void){if(s_surface&&s_frame)(void)papp_disp_present(s_surface);}
static void display_clear(uint16_t color)
{
  if(!s_frame)return;
  for(size_t i=0,n=(size_t)s_width*s_height;i<n;i++)s_frame[i]=color;
  display_flush();
}
static void display_write_frame(const uint16_t *pixels,uint16_t w,uint16_t h,float scale,bool swap)
{
  (void)scale;(void)swap;
  if(!s_surface||!pixels||w!=s_width||h!=s_height)return;
  (void)papp_disp_present_ext(s_surface,pixels);
}
static void display_write_rgb565(const uint16_t *pixels){display_write_frame(pixels,(uint16_t)s_width,(uint16_t)s_height,1.0f,false);}
static void display_write_rect(int x,int y,int w,int h,const uint16_t *pixels)
{
  if(!s_frame||!pixels||w<=0||h<=0)return;
  int source_width=w,sx=0,sy=0;
  if(x<0){sx=-x;w+=x;x=0;} if(y<0){sy=-y;h+=y;y=0;}
  if(x+w>s_width)w=s_width-x;if(y+h>s_height)h=s_height-y;
  if(w<=0||h<=0)return;
  for(int row=0;row<h;row++)memcpy(s_frame+(size_t)(y+row)*s_width+x,
                                  pixels+(size_t)(sy+row)*source_width+sx,(size_t)w*2);
  display_flush();
}
static int touch_read(int *x,int *y)
{
  papp_touch_point_t point;
  if(!s_surface||papp_disp_touch(s_surface,&point,1)<=0)return 0;
  if(x)*x=point.x;if(y)*y=point.y;return 1;
}
static int touch_read_points(pax_touch_point_t *out,int max)
{
  if(!out||max<=0||!s_surface)return 0;
  papp_touch_point_t points[5];if(max>5)max=5;
  int count=papp_disp_touch(s_surface,points,max);
  for(int i=0;i<count;i++){out[i].x=points[i].x;out[i].y=points[i].y;out[i].id=points[i].id;}
  return count;
}

#define POINTER_STICK_DEADZONE 6500
static uint32_t s_pointer_mode_until_ms;
static bool pointer_mode_active(uint32_t now_ms);
static bool s_pointer_a_was_down;
static bool s_pointer_a_suppress_until_release;

static void input_gamepad_read(pax_gamepad_state_t *out)
{
  if(!out)return;memset(out,0,sizeof(*out));
  papp_gamepad_t p;if(!papp_input_gamepad(0,&p))return;
  const uint32_t now_ms=(uint32_t)(papp_time_us()/1000U);
  if(p.rx>POINTER_STICK_DEADZONE||p.rx<-POINTER_STICK_DEADZONE||
     p.ry>POINTER_STICK_DEADZONE||p.ry<-POINTER_STICK_DEADZONE)
    s_pointer_mode_until_ms=now_ms+2000U;
#define MAP_BUTTON(bit,index) do{if(p.buttons&(bit))out->values[index]=1;}while(0)
  MAP_BUTTON(PAPP_BTN_UP,PAX_INPUT_UP);MAP_BUTTON(PAPP_BTN_RIGHT,PAX_INPUT_RIGHT);
  MAP_BUTTON(PAPP_BTN_DOWN,PAX_INPUT_DOWN);MAP_BUTTON(PAPP_BTN_LEFT,PAX_INPUT_LEFT);
  MAP_BUTTON(PAPP_BTN_SELECT,PAX_INPUT_SELECT);MAP_BUTTON(PAPP_BTN_START,PAX_INPUT_START);
  const bool pointer_a_down=(p.buttons&PAPP_BTN_A)!=0;
  if(pointer_mode_active((uint32_t)(papp_time_us()/1000U))&&pointer_a_down)
    s_pointer_a_suppress_until_release=true;
  if(!pointer_a_down)s_pointer_a_suppress_until_release=false;
  if(!pointer_mode_active((uint32_t)(papp_time_us()/1000U))&&!s_pointer_a_suppress_until_release)
    MAP_BUTTON(PAPP_BTN_A,PAX_INPUT_A);
  MAP_BUTTON(PAPP_BTN_B,PAX_INPUT_B);
  MAP_BUTTON(PAPP_BTN_X,PAX_INPUT_X);MAP_BUTTON(PAPP_BTN_Y,PAX_INPUT_Y);
  MAP_BUTTON(PAPP_BTN_L1,PAX_INPUT_L);MAP_BUTTON(PAPP_BTN_R1,PAX_INPUT_R);
  MAP_BUTTON(PAPP_BTN_HOME,PAX_INPUT_MENU);MAP_BUTTON(PAPP_BTN_L3,PAX_INPUT_L);
#undef MAP_BUTTON
}
static int input_l3_read(void){papp_gamepad_t p;return papp_input_gamepad(0,&p)&&(p.buttons&PAPP_BTN_L3);}

/* Archive UI uses the shared PAX pointer widget.  The PAPP2 input interface
 * already exposes merged USB mice/touchpads (INPT v6), so bridge that report
 * into the legacy callback and add the controller's right stick as a pointer.
 * The report is cached because the UI reads pointer buttons and wheel in two
 * consecutive callbacks, while papp_input_mouse() consumes accumulated data. */
static papp_mouse_t s_mouse_report;
static bool s_mouse_report_ready;
static uint32_t s_stick_last_ms;
static int32_t s_stick_remainder_x, s_stick_remainder_y;

static int axis_abs(int value){return value<0?-value:value;}
static int stick_axis_speed(int value)
{
  const int magnitude=axis_abs(value);
  if(magnitude<=POINTER_STICK_DEADZONE)return 0;
  const int range=32767-POINTER_STICK_DEADZONE;
  const int scaled=(magnitude-POINTER_STICK_DEADZONE)*1000/range;
  /* Gentle fine motion near the deadzone, with enough top speed to cross the
   * display comfortably. */
  const int speed=70+(scaled*scaled*950)/(1000*1000);
  return value<0?-speed:speed;
}
static bool pointer_mode_active(uint32_t now_ms)
{
  return (int32_t)(s_pointer_mode_until_ms-now_ms)>0;
}
static int input_mouse_read(int *dx,int *dy,int *buttons)
{
  if(dx)*dx=0;if(dy)*dy=0;if(buttons)*buttons=0;
  memset(&s_mouse_report,0,sizeof(s_mouse_report));
  (void)papp_input_mouse(&s_mouse_report);
  s_mouse_report_ready=true;

  /* K400 touchpads often report small relative counts. A modest gain makes
   * those gestures usable on the 1024x600 panel without changing button data. */
  int move_x=s_mouse_report.dx*2,move_y=s_mouse_report.dy*2;
  uint32_t mouse_buttons=0;
  if(s_mouse_report.buttons&PAPP_MOUSE_LEFT)mouse_buttons|=1;
  if(s_mouse_report.buttons&PAPP_MOUSE_RIGHT)mouse_buttons|=2;
  if(s_mouse_report.buttons&PAPP_MOUSE_MIDDLE)mouse_buttons|=4;
  /* Preserve very short touchpad clicks which may have been released before
   * this frame. LVGL sees a one-frame press and releases it on the next read. */
  if(s_mouse_report.clicks&PAPP_MOUSE_LEFT)mouse_buttons|=1;
  if(s_mouse_report.clicks&PAPP_MOUSE_RIGHT)mouse_buttons|=2;
  if(s_mouse_report.clicks&PAPP_MOUSE_MIDDLE)mouse_buttons|=4;

  papp_gamepad_t pad={0};
  const uint32_t now_ms=(uint32_t)(papp_time_us()/1000U);
  if(papp_input_gamepad(0,&pad)){
    const int speed_x=stick_axis_speed(pad.rx);
    const int speed_y=stick_axis_speed(pad.ry);
    if(speed_x||speed_y){
      s_pointer_mode_until_ms=now_ms+2000U;
      uint32_t elapsed=s_stick_last_ms?(uint32_t)(now_ms-s_stick_last_ms):16U;
      if(elapsed>40U)elapsed=40U;
      const int32_t accumulated_x=s_stick_remainder_x+speed_x*(int32_t)elapsed;
      const int32_t accumulated_y=s_stick_remainder_y+speed_y*(int32_t)elapsed;
      const int32_t stick_x=accumulated_x/1000;
      const int32_t stick_y=accumulated_y/1000;
      s_stick_remainder_x=accumulated_x-stick_x*1000;
      s_stick_remainder_y=accumulated_y-stick_y*1000;
      move_x+=stick_x;
      move_y+=stick_y;
    }else{
      s_stick_remainder_x=0;
      s_stick_remainder_y=0;
    }
    s_stick_last_ms=now_ms;
    const bool pointer_a_down=(pad.buttons&PAPP_BTN_A)!=0;
    if(pointer_mode_active(now_ms)&&pointer_a_down&&!s_pointer_a_was_down){
      mouse_buttons|=1;
      s_pointer_a_suppress_until_release=true;
    }
    s_pointer_a_was_down=pointer_a_down;
  }else{
    s_stick_last_ms=0;
    s_pointer_a_was_down=false;
    s_stick_remainder_x=0;
    s_stick_remainder_y=0;
  }
  if(dx)*dx=move_x;if(dy)*dy=move_y;if(buttons)*buttons=(int)mouse_buttons;
  return move_x!=0||move_y!=0||mouse_buttons!=0||s_mouse_report.connected;
}
static int input_mouse_scroll_read(int *wheel)
{
  const int amount=s_mouse_report_ready?(int)s_mouse_report.wheel:0;
  if(wheel)*wheel=amount;
  s_mouse_report_ready=false;
  return amount!=0;
}

static int input_keyboard_read(pax_keyboard_event_t *out)
{
  if(!out)return 0;papp_input_event_t e;
  while(papp_input_poll_event(&e)){
    if(e.type!=PAPP_EV_KEY_DOWN&&e.type!=PAPP_EV_KEY_UP)continue;
    int key=e.text?e.text:0;
    if(!key){switch(e.code){case 0x28:key=PAX_KEY_ENTER;break;case 0x2A:key=8;break;case 0x4C:key=127;break;case 0x29:key=27;break;
      case 0x4F:key=PAX_KEY_RIGHT;break;case 0x50:key=PAX_KEY_LEFT;break;case 0x51:key=PAX_KEY_DOWN;break;case 0x52:key=PAX_KEY_UP;break;default:continue;}}
    out->key=key;out->down=e.type==PAPP_EV_KEY_DOWN;return 1;
  }
  return 0;
}

static int list_dir_count(const char *path,char *buffer,size_t capacity)
{
  /* Build the legacy NUL-separated list from the current FS v2 directory API.
   * Directory names keep the trailing slash expected by the shared browser. */
  if(!path||!buffer||!capacity||!s_fs||!s_fs->opendir||!s_fs->readdir||!s_fs->closedir)return -1;
  papp_dir_t *dir=s_fs->opendir(path);if(!dir)return -1;
  size_t used=0;int count=0;papp_dirent_t entry;
  while(s_fs->readdir(dir,&entry)>0){
    size_t length=strnlen(entry.name,sizeof(entry.name));
    if(length==0||length>=sizeof(entry.name))continue;
    const size_t extra=entry.is_dir?1U:0U;
    if(used+length+extra+1>capacity)break;
    memcpy(buffer+used,entry.name,length);used+=length;
    if(extra)buffer[used++]='/';
    buffer[used++]=0;count++;
  }
  s_fs->closedir(dir);
  if(used<capacity)buffer[used]=0;
  return count;
}
static size_t list_dir_bytes(const char *buffer,size_t capacity,int count)
{
  size_t used=0;
  for(int i=0;i<count&&used<capacity;i++){
    const char *end=memchr(buffer+used,0,capacity-used);
    if(!end)return 0; /* malformed/truncated provider output */
    used=(size_t)(end-buffer)+1;
  }
  return used;
}
static native_file_t *file_wrap(papp_file_t *file,bool writing)
{
  native_file_t *out=papp_alloc(sizeof(*out),PAPP_MEM_LARGE,16);
  if(!out){if(file)s_fs->close(file);return NULL;}
  memset(out,0,sizeof(*out));out->file=file;out->writing=writing;return out;
}
static void wifi_status_snapshot(pax_wifi_status_t *status)
{
  memset(status,0,sizeof(*status));status->magic=PAX_WIFI_SETTINGS_MAGIC;
  papp_net_info_t info={0};if(s_net&&s_net->info)s_net->info(&info);
  if(s_wifi_connecting&&info.state==PAPP_NET_CONNECTED&&strcmp(info.ssid,s_wifi_target)==0){s_wifi_connecting=false;s_wifi_failed=false;}
  else if(s_wifi_connecting&&info.state==PAPP_NET_FAILED){s_wifi_connecting=false;s_wifi_failed=true;}
  strlcpy(status->ssid,info.ssid,sizeof(status->ssid));
  status->password_set=info.ssid[0]?1:0;
  status->status=s_wifi_connecting?1:s_wifi_failed?-1:(info.state==PAPP_NET_CONNECTED?0:-2);
  status->channel=info.channel;status->frequency_mhz=info.channel?2407+info.channel*5:0;
}
static int wifi_scan_snapshot(pax_wifi_scan_status_t *out)
{
  if(s_wifi_scan.state==0){memset(out,0,sizeof(*out));out->magic=PAX_WIFI_SCAN_MAGIC;out->state=2;
    strlcpy(out->message,"Press SCAN NEARBY to search",sizeof(out->message));}
  else *out=s_wifi_scan;
  return 0;
}
static void wifi_scan_run(void)
{
  memset(&s_wifi_scan,0,sizeof(s_wifi_scan));s_wifi_scan.magic=PAX_WIFI_SCAN_MAGIC;s_wifi_scan.state=1;
  strlcpy(s_wifi_scan.message,"Scanning nearby Wi-Fi",sizeof(s_wifi_scan.message));
  if(!s_net||!s_net->scan){s_wifi_scan.state=-1;strlcpy(s_wifi_scan.message,"Wi-Fi scan unavailable",sizeof(s_wifi_scan.message));return;}
  papp_net_ap_t aps[PAX_WIFI_SCAN_MAX];int n=s_net->scan(aps,PAX_WIFI_SCAN_MAX,15000);
  if(n<0){s_wifi_scan.state=-1;strlcpy(s_wifi_scan.message,"Wi-Fi scan failed",sizeof(s_wifi_scan.message));return;}
  for(int i=0;i<n&&i<(int)PAX_WIFI_SCAN_MAX;i++)pax_wifi_scan_add(&s_wifi_scan,aps[i].ssid,aps[i].rssi,aps[i].channel,aps[i].secure);
  s_wifi_scan.state=2;s_wifi_scan.generation++;
  snprintf(s_wifi_scan.message,sizeof(s_wifi_scan.message),"%u networks found",(unsigned)s_wifi_scan.count);
}
static int wifi_apply(const pax_wifi_request_t *request)
{
  if(!pax_wifi_request_valid(request)||!s_net||!s_net->join)return PAPP_E_ARG;
  const char *password=request->replace_password?request->password:"";
  int rc=s_net->join(request->ssid,password,15000);
  s_wifi_connecting=rc==PAPP_E_OK;s_wifi_failed=false;strlcpy(s_wifi_target,request->ssid,sizeof(s_wifi_target));
  return rc;
}
static void *file_open(const char *path,const char *mode)
{
  if(!path||!mode||!s_fs)return NULL;bool writing=strpbrk(mode,"wa+")!=NULL;
  native_file_t *file=file_wrap(NULL,writing);if(!file)return NULL;
  if(!strcmp(path,PAX_WIFI_SETTINGS_FILE)){file->pseudo=1;if(!writing){pax_wifi_status_t status;wifi_status_snapshot(&status);memcpy(file->data,&status,sizeof(status));file->length=sizeof(status);}return file;}
  if(!strcmp(path,PAX_WIFI_SCAN_FILE)){file->pseudo=2;if(!writing){pax_wifi_scan_status_t scan;wifi_scan_snapshot(&scan);memcpy(file->data,&scan,sizeof(scan));file->length=sizeof(scan);}return file;}
  file->file=s_fs->open(path,mode);if(!file->file){papp_free(file);return NULL;}return file;
}
static int file_close(void *handle)
{
  native_file_t *file=handle;if(!file)return -1;int result=0;
  if(file->pseudo==1&&file->writing){if(file->length!=sizeof(pax_wifi_request_t))result=-1;
    else result=wifi_apply((const pax_wifi_request_t *)file->data)==PAPP_E_OK?0:-1;}
  else if(file->pseudo==2&&file->writing){if(file->length!=sizeof(pax_wifi_scan_request_t)||((pax_wifi_scan_request_t*)file->data)->magic!=PAX_WIFI_SCAN_MAGIC)result=-1;else wifi_scan_run();}
  else if(file->file)result=s_fs->close(file->file);
  memset(file->data,0,sizeof(file->data));papp_free(file);return result;
}
static size_t file_read(void *ptr,size_t size,size_t count,void *handle)
{
  native_file_t *file=handle;if(!file||!size||!count)return 0;
  size_t bytes=size*count;if(bytes/size!=count)return 0;
  if(file->pseudo){size_t left=file->length-file->position;if(bytes>left)bytes=left;if(bytes){memcpy(ptr,file->data+file->position,bytes);file->position+=bytes;}return bytes/size;}
  return s_fs->read(file->file,ptr,bytes)/size;
}
static size_t file_write(const void *ptr,size_t size,size_t count,void *handle)
{
  native_file_t *file=handle;if(!file||!size||!count)return 0;size_t bytes=size*count;if(bytes/size!=count)return 0;
  if(file->pseudo){if(bytes>sizeof(file->data)-file->length)return 0;memcpy(file->data+file->length,ptr,bytes);file->length+=bytes;return count;}
  return s_fs->write(file->file,ptr,bytes)/size;
}
static int file_seek(void *handle,long offset,int whence)
{
  native_file_t *file=handle;if(!file)return -1;if(file->pseudo){long base=whence==SEEK_SET?0:whence==SEEK_CUR?(long)file->position:(long)file->length;long pos=base+offset;if(pos<0||(size_t)pos>file->length)return -1;file->position=(size_t)pos;return 0;}
  return s_fs->seek(file->file,offset,whence);
}
static long file_tell(void *handle){native_file_t *file=handle;return !file?-1:file->pseudo?(long)file->position:s_fs->tell(file->file);}
static int file_list_dir(const char *path,char *buffer,int capacity){return list_dir_count(path,buffer,capacity>0?(size_t)capacity:0);}
static int file_stat(const char *path,pax_file_stat_t *out)
{
  if(!path||!out||!s_fs)return -1;memset(out,0,sizeof(*out));
  papp_stat_t stat={0};
  if(s_fs->stat&&s_fs->stat(path,&stat)==0){out->is_dir=stat.is_dir;out->size=(uint64_t)stat.size;return 0;}
  long size=s_fs->size(path);
  if(size>=0){out->size=(uint64_t)size;return 0;}
  return -1;
}
static int file_mkdir(const char *path){return s_fs->mkdir(path);}
static int file_remove(const char *path){return s_fs->remove(path);}
static int file_rename(const char *from,const char *to){return s_fs->rename? s_fs->rename(from,to):-1;}

static int archive_auth_set(const char *user,const char *sig)
{
  if(!user||!sig||strlen(user)>=sizeof(s_archive_user)||strlen(sig)>=sizeof(s_archive_sig))return -1;
  for(const char *p=user;*p;p++)if((unsigned char)*p<0x21||(unsigned char)*p>0x7e||strchr("\";,\\",*p))return -1;
  for(const char *p=sig;*p;p++)if((unsigned char)*p<0x21||(unsigned char)*p>0x7e||strchr("\";,\\",*p))return -1;
  strlcpy(s_archive_user,user,sizeof(s_archive_user));strlcpy(s_archive_sig,sig,sizeof(s_archive_sig));return 0;
}
static int archive_auth_get(char *out,size_t capacity)
{
  if(!out||!capacity)return -1;out[0]=0;if(!s_archive_user[0]||!s_archive_sig[0])return 0;
  int n=snprintf(out,capacity,"logged-in-user=%s; logged-in-sig=%s",s_archive_user,s_archive_sig);
  return n>0&&(size_t)n<capacity?n:-1;
}
static void archive_load_s3_credentials(void)
{
  memset(s_archive_s3_access,0,sizeof(s_archive_s3_access));
  memset(s_archive_s3_secret,0,sizeof(s_archive_s3_secret));
  if(!s_fs)return;
  papp_file_t *file=s_fs->open(ARCHIVE_S3_KEYS_FILE,"rb");if(!file)return;
  char data[sizeof(s_archive_s3_access)+sizeof(s_archive_s3_secret)+2]={0};
  size_t length=s_fs->read(file,data,sizeof(data)-1);s_fs->close(file);
  char *separator=memchr(data,'\n',length);if(!separator)return;*separator=0;
  char *secret=separator+1;char *end=memchr(secret,'\n',length-(size_t)(secret-data));if(end)*end=0;
  size_t access_length=strlen(data),secret_length=strlen(secret);
  if(access_length>=sizeof(s_archive_s3_access)||secret_length>=sizeof(s_archive_s3_secret))return;
  strlcpy(s_archive_s3_access,data,sizeof(s_archive_s3_access));
  strlcpy(s_archive_s3_secret,secret,sizeof(s_archive_s3_secret));
}
static void archive_progress(uint32_t state,int result,const char *status)
{
  if(s_archive_mutex)papp_mutex_lock(s_archive_mutex);
  s_archive_progress.state=state;s_archive_progress.result=result;
  if(status)strlcpy(s_archive_progress.status,status,sizeof(s_archive_progress.status));
  if(s_archive_mutex)papp_mutex_unlock(s_archive_mutex);
}
static bool archive_make_parent_dirs(const char *path)
{
  if(!path||strncmp(path,"/sd/",4)!=0||strstr(path,"..")||strstr(path,"/./"))return false;
  char parent[256];if(strlen(path)>=sizeof(parent))return false;strlcpy(parent,path,sizeof(parent));
  char *slash=strrchr(parent,'/');if(!slash||slash==parent)return false;*slash=0;
  for(char *p=parent+1;*p;p++)if(*p=='/'){*p=0;(void)s_fs->mkdir(parent);*p='/';}
  (void)s_fs->mkdir(parent);return true;
}

/* Some Archive.org download endpoints use chunked transfer encoding, which
 * has no Content-Length. Ask HEAD first, then use a one-byte range request to
 * read the total from Content-Range when the CDN supports ranges. */
static long archive_probe_total(const char *url, const char *headers)
{
  if (!s_net || !s_net->http_open || !s_net->http_length || !s_net->http_close)
    return -1;
  papp_http_req_t req = {.method="HEAD", .url=url, .headers=headers,
                         .timeout_ms=10000, .max_redirects=5};
  int status = 0;
  papp_http_t *http = s_net->http_open(&req, &status);
  long total = -1;
  if (http) {
    if (status >= 200 && status < 300) total = s_net->http_length(http);
    s_net->http_close(http);
  }
  if (total > 0) return total;

  char range_headers[1500];
  int n = snprintf(range_headers, sizeof(range_headers), "%sRange: bytes=0-0\r\n",
                   headers ? headers : "");
  if (n <= 0 || (size_t)n >= sizeof(range_headers)) return -1;
  req.method = "GET";
  req.headers = range_headers;
  http = s_net->http_open(&req, &status);
  if (!http) return -1;
  char content_range[96] = "";
  if (status == 206 && s_net->http_header)
    (void)s_net->http_header(http, "Content-Range", content_range, sizeof(content_range));
  s_net->http_close(http);
  char *slash = strrchr(content_range, '/');
  if (slash == NULL || slash[1] == '\0' || slash[1] == '*') return -1;
  char *end = NULL;
  long range_total = strtol(slash + 1, &end, 10);
  return end != slash + 1 && range_total > 0 ? range_total : -1;
}

static bool archive_url_decode_path(const char *src, char *dst, size_t capacity)
{
  static const char hex[] = "0123456789abcdef";
  if (!src || !dst || capacity == 0) return false;
  size_t used = 0;
  while (*src) {
    unsigned char value = (unsigned char)*src++;
    if (value == '%') {
      if (!src[0] || !src[1]) return false;
      const char a = src[0], b = src[1];
      const char *hi = strchr(hex, (char)(a >= 'A' && a <= 'F' ? a + 32 : a));
      const char *lo = strchr(hex, (char)(b >= 'A' && b <= 'F' ? b + 32 : b));
      if (!hi || !lo) return false;
      value = (unsigned char)(((unsigned)(hi - hex) << 4) | (unsigned)(lo - hex));
      src += 2;
    }
    if (value == 0 || used + 1 >= capacity) return false;
    dst[used++] = (char)value;
  }
  dst[used] = '\0';
  return used > 0;
}

static bool archive_json_string_value(const char *value, char *out, size_t capacity)
{
  if (!value || !out || capacity == 0 || *value != '"') return false;
  size_t used = 0;
  value++;
  while (*value && *value != '"') {
    unsigned char c = (unsigned char)*value++;
    if (c == '\\') {
      c = (unsigned char)*value++;
      if (!c) return false;
      if (c == '"' || c == '\\' || c == '/') { /* JSON single-character escapes */ }
      else if (c == 'b') c = '\b';
      else if (c == 'f') c = '\f';
      else if (c == 'n') c = '\n';
      else if (c == 'r') c = '\r';
      else if (c == 't') c = '\t';
      else return false; /* IA file names are plain UTF-8, not \u escaped. */
    }
    if (used + 1 >= capacity) return false;
    out[used++] = (char)c;
  }
  if (*value != '"') return false;
  out[used] = '\0';
  return true;
}

static const char *archive_json_field(const char *object, const char *end, const char *key)
{
  char quoted[32];
  int n = snprintf(quoted, sizeof(quoted), "\"%s\"", key);
  if (n <= 0 || (size_t)n >= sizeof(quoted)) return NULL;
  const char *field = object;
  while ((field = strstr(field, quoted)) != NULL && field < end) {
    const char *value = field + n;
    while (value < end && (*value == ' ' || *value == '\t' || *value == '\r' || *value == '\n')) value++;
    if (value < end && *value++ == ':') {
      while (value < end && (*value == ' ' || *value == '\t' || *value == '\r' || *value == '\n')) value++;
      if (value < end) return value;
    }
    field += n;
  }
  return NULL;
}

static long archive_metadata_total(const char *url, const char *headers)
{
  if (!s_net || !s_net->http_open || !s_net->http_read || !s_net->http_close) return -1;
  static const char prefix[] = "/download/";
  const char *scheme = strstr(url, "://");
  if (!scheme) return -1;
  const char *path = strchr(scheme + 3, '/');
  const char *download = path ? strstr(path, prefix) : NULL;
  if (!download) return -1;
  const char *id = download + sizeof(prefix) - 1;
  const char *id_end = strchr(id, '/');
  if (!id_end || id_end == id || (size_t)(id_end - id) >= 128) return -1;
  char id_encoded[128], identifier[128], filename_encoded[256], filename[256];
  size_t id_length = (size_t)(id_end - id);
  memcpy(id_encoded, id, id_length); id_encoded[id_length] = '\0';
  const char *file = id_end + 1;
  size_t file_length = strcspn(file, "?#");
  if (!file_length || file_length >= sizeof(filename_encoded)) return -1;
  memcpy(filename_encoded, file, file_length); filename_encoded[file_length] = '\0';
  if (!archive_url_decode_path(id_encoded, identifier, sizeof(identifier)) ||
      !archive_url_decode_path(filename_encoded, filename, sizeof(filename))) return -1;
  for (const char *p = identifier; *p; p++)
    if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
          (*p >= '0' && *p <= '9') || *p == '-' || *p == '_' || *p == '.')) return -1;

  char metadata_url[384];
  int n = snprintf(metadata_url, sizeof(metadata_url), "https://archive.org/metadata/%s/files", identifier);
  if (n <= 0 || (size_t)n >= sizeof(metadata_url)) return -1;
  papp_http_req_t req = {.url=metadata_url, .headers=headers, .timeout_ms=12000, .max_redirects=5};
  int status = 0;
  papp_http_t *http = s_net->http_open(&req, &status);
  if (!http || status < 200 || status >= 300) {
    if (http) s_net->http_close(http);
    return -1;
  }
  const size_t capacity = 512U * 1024U;
  char *json = papp_alloc(capacity, PAPP_MEM_LARGE, 16);
  if (!json) { s_net->http_close(http); return -1; }
  size_t used = 0;
  int read_error = 0;
  while (used + 1 < capacity) {
    int got = s_net->http_read(http, json + used, capacity - used - 1);
    if (got == 0) break;
    if (got < 0) { read_error = got; break; }
    used += (size_t)got;
  }
  s_net->http_close(http);
  json[used] = '\0';
  long total = -1;
  const char *array = strstr(json, "\"result\"");
  if (array) array = strchr(array, '[');
  if (!read_error && used + 1 < capacity && array) {
    const char *cursor = array + 1;
    while ((cursor = strchr(cursor, '{')) != NULL && cursor < json + used) {
      const char *object_end = strchr(cursor, '}');
      if (!object_end || object_end >= json + used) break;
      const char *name_value = archive_json_field(cursor, object_end, "name");
      char candidate[256];
      if (name_value && archive_json_string_value(name_value, candidate, sizeof(candidate)) &&
          strcmp(candidate, filename) == 0) {
        const char *size_value = archive_json_field(cursor, object_end, "size");
        if (size_value) {
          char *end = NULL;
          const char *number = *size_value == '"' ? size_value + 1 : size_value;
          long parsed = strtol(number, &end, 10);
          if (end != number && parsed > 0)
            total = parsed;
        }
        break;
      }
      cursor = object_end + 1;
    }
  }
  papp_free(json);
  return total;
}

static int archive_download_worker(void *unused)
{
  (void)unused;
  if(!s_net||!s_fs||!s_net->up||s_net->up(12000)!=PAPP_E_OK){archive_progress(3,PAPP_E_NOT_CONNECTED,"No network connection");return -1;}
  char part[288];if(snprintf(part,sizeof(part),"%s.part",s_archive_path)>=(int)sizeof(part)||!archive_make_parent_dirs(s_archive_path)){
    archive_progress(3,PAPP_E_ARG,"Invalid download path");return -1;
  }
  char headers[1400]="";char host[96]="";const char *start=strstr(s_archive_url,"://");
  if(start){start+=3;size_t n=0;while(start[n]&&start[n]!='/'&&start[n]!=':'&&n+1<sizeof(host)){host[n]=start[n];n++;}host[n]=0;}
  for(size_t i=0;host[i];i++)if(host[i]>='A'&&host[i]<='Z')host[i]=(char)(host[i]-'A'+'a');
  const size_t host_len=strlen(host);
  const bool archive_host=strcmp(host,"archive.org")==0||
      (host_len>12&&strcmp(host+host_len-12,".archive.org")==0);
  char cookie[1100]="";
  if(archive_host&&archive_auth_get(cookie,sizeof(cookie))>0)
    snprintf(headers,sizeof(headers),"Cookie: %s\r\n",cookie);
  if(strcmp(host,"s3.us.archive.org")==0&&s_archive_s3_access[0]&&s_archive_s3_secret[0])
    snprintf(headers,sizeof(headers),"Authorization: LOW %s:%s\r\n",s_archive_s3_access,s_archive_s3_secret);
  long probed_total = archive_probe_total(s_archive_url, headers[0] ? headers : NULL);
  if (probed_total <= 0)
    probed_total = archive_metadata_total(s_archive_url, headers[0] ? headers : NULL);
  papp_http_req_t req={.url=s_archive_url,.headers=headers[0]?headers:NULL,.timeout_ms=30000,.max_redirects=5};
  int status=0;papp_http_t *http=s_net->http_open(&req,&status);
  if(!http||status<200||status>=300){if(http)s_net->http_close(http);archive_progress(3,status,"Archive server rejected the download");return -1;}
  long expected=s_net->http_length(http);
  if (expected <= 0) expected = probed_total;
  if (expected > UINT32_MAX) expected = -1;
  s_fs->remove(part);
  papp_file_t *file=s_fs->open(part,"wb");
  if(!file){s_net->http_close(http);archive_progress(3,PAPP_E_IO,"Could not create the SD file");return -1;}
  if(s_archive_mutex)papp_mutex_lock(s_archive_mutex);
  s_archive_progress.state=1;s_archive_progress.done=0;s_archive_progress.total=expected>0?(uint32_t)expected:0;
  strlcpy(s_archive_progress.status,"Downloading from Internet Archive",sizeof(s_archive_progress.status));
  if(s_archive_mutex)papp_mutex_unlock(s_archive_mutex);
  /* Keep the transfer buffer out of the task stack. This worker also holds
   * request/header/path buffers, and the PAPP task stack must leave room for
   * the HTTP and libc call frames. */
  uint8_t *buffer=papp_alloc(8192,PAPP_MEM_LARGE,16);
  if(!buffer){s_fs->close(file);s_net->http_close(http);s_fs->remove(part);
    archive_progress(3,PAPP_E_NOMEM,"Not enough memory for download");return -1;}
  uint64_t total=0;int error=0;
  for(;;){
    if(papp_exit_requested()){error=PAPP_E_EXIT;break;}
    int n=s_net->http_read(http,buffer,sizeof(buffer));if(n==0)break;if(n<0){error=n;break;}
    size_t written=s_fs->write(file,buffer,(size_t)n);if(written!=(size_t)n){error=PAPP_E_IO;break;}total+=(uint32_t)n;
    if(s_archive_mutex)papp_mutex_lock(s_archive_mutex);
    s_archive_progress.done=total>UINT32_MAX?UINT32_MAX:(uint32_t)total;
    if(expected>0)s_archive_progress.total=(uint32_t)expected;
    if(s_archive_mutex)papp_mutex_unlock(s_archive_mutex);
  }
  papp_free(buffer);s_fs->close(file);s_net->http_close(http);
  if(error==0&&expected>0&&total<(uint64_t)expected)error=PAPP_E_IO;
  if(error==0){s_fs->remove(s_archive_path);if(!s_fs->rename||s_fs->rename(part,s_archive_path)!=0)error=PAPP_E_IO;}
  if(error!=0){s_fs->remove(part);archive_progress(3,error,error==PAPP_E_EXIT?"Download cancelled":"Download failed; check SD and network");return -1;}
  archive_progress(2,0,"Download complete");return 0;
}
static int archive_download_start(const char *url,const char *path)
{
  if(!url||!path||strncmp(url,"https://",8)!=0||strlen(url)>=sizeof(s_archive_url)||strlen(path)>=sizeof(s_archive_path))return PAPP_E_ARG;
  const char *host_start=url+8;const char *host_end=host_start;
  while(*host_end&&*host_end!='/'&&*host_end!='?'&&*host_end!='#'&&*host_end!=':')host_end++;
  size_t host_len=(size_t)(host_end-host_start);
  if(host_len==0||host_len>=96)return PAPP_E_ARG;
  char host[96];memcpy(host,host_start,host_len);host[host_len]=0;
  for(size_t i=0;i<host_len;i++)if(host[i]>='A'&&host[i]<='Z')host[i]=(char)(host[i]-'A'+'a');
  const bool archive_host=strcmp(host,"archive.org")==0||
      (host_len>12&&strcmp(host+host_len-12,".archive.org")==0);
  if(!archive_host||strncmp(path,"/sd/",4)!=0||strstr(path,".."))return PAPP_E_ARG;
  if(s_archive_mutex)papp_mutex_lock(s_archive_mutex);
  const bool active=s_archive_progress.state==1;
  if(s_archive_mutex)papp_mutex_unlock(s_archive_mutex);
  if(active)return -2;
  if(s_archive_thread){(void)papp_thread_join(s_archive_thread,PAPP_WAIT_FOREVER,NULL);s_archive_thread=NULL;}
  archive_load_s3_credentials();
  strlcpy(s_archive_url,url,sizeof(s_archive_url));strlcpy(s_archive_path,path,sizeof(s_archive_path));
  if(s_archive_mutex)papp_mutex_lock(s_archive_mutex);memset(&s_archive_progress,0,sizeof(s_archive_progress));
  s_archive_progress.state=1;strlcpy(s_archive_progress.status,"Starting download",sizeof(s_archive_progress.status));
  if(s_archive_mutex)papp_mutex_unlock(s_archive_mutex);
  papp_thread_cfg_t cfg={.name="ia_download",.stack_size=16384,.prio=PAPP_PRIO_NORMAL,.core=-1};
  s_archive_thread=papp_thread_create(archive_download_worker,NULL,&cfg);
  if(!s_archive_thread){archive_progress(3,PAPP_E_NOMEM,"Could not start download worker");return PAPP_E_NOMEM;}
  return 0;
}
static int archive_download_status(pax_install_progress_t *out)
{
  if(!out)return -1;if(s_archive_mutex)papp_mutex_lock(s_archive_mutex);*out=s_archive_progress;
  if(s_archive_mutex)papp_mutex_unlock(s_archive_mutex);return 0;
}

static void *dir_open(const char *path)
{
  native_dir_t *d=papp_alloc(sizeof(*d),PAPP_MEM_LARGE,16);if(!d)return NULL;
  d->names=papp_alloc(FILE_BUFFER,PAPP_MEM_LARGE,16);if(!d->names){papp_free(d);return NULL;}
  memset(d->names,0,FILE_BUFFER);
  int count=list_dir_count(path,d->names,FILE_BUFFER);if(count<0){papp_free(d->names);papp_free(d);return NULL;}
  d->length=list_dir_bytes(d->names,FILE_BUFFER,count);if(count&&d->length==0){papp_free(d->names);papp_free(d);return NULL;}
  d->position=0;return d;
}
static int dir_read(void *handle,char *name,size_t capacity,int *is_dir)
{
  native_dir_t *d=handle;if(!d||!name||!capacity||d->position>=d->length)return 0;
  const char *item=d->names+d->position;size_t n=strlen(item);if(n>=capacity)n=capacity-1;memcpy(name,item,n);name[n]=0;
  if(is_dir)*is_dir=n>0&&name[n-1]=='/';d->position+=strlen(item)+1;return 1;
}
static int dir_close(void *handle){native_dir_t *d=handle;if(!d)return -1;papp_free(d->names);papp_free(d);return 0;}

static int task_trampoline(void *arg){native_task_t *task=arg;void(*fn)(void*)=task->fn;void *opaque=task->arg;papp_free(task);fn(opaque);return 0;}
static int task_create(void(*fn)(void*),const char *name,uint32_t stack,void *arg,int priority,void *out,int core)
{
  (void)core;if(!fn||!out||!s_thread)return -1;native_task_t *task=papp_alloc(sizeof(*task),PAPP_MEM_LARGE,16);if(!task)return -1;
  task->fn=fn;task->arg=arg;papp_thread_cfg_t cfg={.name=name,.stack_size=stack,.prio=priority>=4?PAPP_PRIO_HIGH:PAPP_PRIO_NORMAL,.core=-1};
  papp_thread_t *thread=papp_thread_create(task_trampoline,task,&cfg);if(!thread){papp_free(task);return -1;}*(papp_thread_t**)out=thread;return 0;
}
static void task_delete(void *handle){if(handle&&s_thread)(void)papp_thread_join(handle,PAPP_WAIT_FOREVER,NULL);}
static char *settings_rom_path_get(void){return s_rom_path;}
static void settings_rom_path_set(const char *path){if(path)strlcpy(s_rom_path,path,sizeof(s_rom_path));}

static int device_status_get(pax_device_status_t *out)
{
  if(!out)return -1;memset(out,0,sizeof(*out));papp_net_info_t net={0};if(s_net&&s_net->info)s_net->info(&net);
  out->network_type=net.state==PAPP_NET_CONNECTED?PAX_NETWORK_WIFI:PAX_NETWORK_NONE;out->battery_percent=-1;
  papp_datetime_t now;if(papp_local_time(&now))snprintf(out->local_time,sizeof(out->local_time),"%02u:%02u",now.hour,now.minute);return 0;
}
static int net_ready(void){return s_net&&s_net->up?s_net->up(12000):PAPP_E_UNSUPPORTED;}
static uint32_t ip_to_host(const uint8_t ip[4]){return (uint32_t)ip[0]<<24|(uint32_t)ip[1]<<16|(uint32_t)ip[2]<<8|ip[3];}
static int net_ipv4(uint32_t *ip,uint32_t *mask)
{
  if(net_ready()!=PAPP_E_OK)return 0;papp_net_info_t info={0};s_net->info(&info);if(info.state!=PAPP_NET_CONNECTED)return 0;
  if(ip)*ip=ip_to_host(info.ip);if(mask)*mask=ip_to_host(info.mask);return 1;
}
static int net_resolve(const char *host,uint32_t *out)
{
  if(!host||!out||net_ready()!=PAPP_E_OK)return 0;papp_addr_t addr={0};
  if(s_net->resolve(host,&addr,15000)!=PAPP_E_OK)return 0;*out=ip_to_host(addr.ip);return 1;
}
static int socket_slot(papp_sock_t *sock,bool tls){if(!sock)return -1;for(int i=0;i<MAX_SOCKETS;i++)if(!s_sockets[i].sock){s_sockets[i].sock=sock;s_sockets[i].tls=tls;return i;}s_net->close(sock);return -1;}
static int net_tcp_connect(uint32_t ip,uint16_t port)
{
  if(net_ready()!=PAPP_E_OK)return -1;int error=0;papp_sock_t *sock=s_net->socket(PAPP_SOCK_TCP,&error);if(!sock)return -1;
  papp_addr_t addr={.family=PAPP_AF_INET,.port=port,.ip={(uint8_t)(ip>>24),(uint8_t)(ip>>16),(uint8_t)(ip>>8),(uint8_t)ip}};
  if(s_net->connect(sock,&addr,15000)!=PAPP_E_OK){s_net->close(sock);return -1;}return socket_slot(sock,false);
}
static int net_tls_connect(const char *host,uint16_t port)
{
  if(net_ready()!=PAPP_E_OK)return -1;
  papp_tls_cfg_t cfg={.timeout_ms=20000};
  int error=PAPP_E_IO;
  for(int attempt=0;attempt<3;attempt++){
    papp_sock_t *sock=s_net->tls_connect(host,port,&cfg,&error);
    if(sock)return socket_slot(sock,true);
    service_log("Internet Archive: TLS connect to %s:%u failed (%d), attempt %d/3\n",
                host,(unsigned)port,error,attempt+1);
    /* Retry only failures that can indicate a dropped network path during
     * DNS/TCP/TLS setup. Never weaken certificate checks or retry bad input,
     * auth failures, or a certificate validation failure as insecure TLS. */
    if(attempt==2 || (error!=PAPP_E_RESET && error!=PAPP_E_TIMEOUT && error!=PAPP_E_IO))
      break;
    service_delay(250U*(attempt+1));
    if(net_ready()!=PAPP_E_OK)break;
  }
  return -1;
}
static int net_send(int slot,const void *buf,int len)
{
  if(slot<0||slot>=MAX_SOCKETS||!s_sockets[slot].sock||len<0)return -1;
  int n=s_net->send(s_sockets[slot].sock,buf,(size_t)len,0);return n==PAPP_E_TIMEOUT?0:n;
}
static int net_recv(int slot,void *buf,int len)
{
  if(slot<0||slot>=MAX_SOCKETS||!s_sockets[slot].sock||len<0)return -1;
  int n=s_net->recv(s_sockets[slot].sock,buf,(size_t)len,0);return n==PAPP_E_TIMEOUT?-2:n;
}
static int net_tls_recv(int slot,void *buf,int len)
{
  if(slot<0||slot>=MAX_SOCKETS||!s_sockets[slot].sock||!s_sockets[slot].tls||len<0)return -1;
  /* The legacy HTTP reader uses 0 for "no TLS data yet" and retries. Keep
   * PAPP_E_TIMEOUT distinct from a real TLS/socket error so HTTPS responses
   * are not discarded on the first non-blocking read. */
  int n=s_net->recv(s_sockets[slot].sock,buf,(size_t)len,0);return n==PAPP_E_TIMEOUT?0:n;
}
static int net_poll(int slot)
{
  if(slot<0||slot>=MAX_SOCKETS||!s_sockets[slot].sock)return -1;papp_poll_t p={.sock=s_sockets[slot].sock,.want=PAPP_POLL_IN|PAPP_POLL_OUT};
  int rc=s_net->poll(&p,1,0);if(rc<0)return -1;return (p.got&PAPP_POLL_IN?1:0)|(p.got&PAPP_POLL_OUT?2:0)|(p.got&PAPP_POLL_ERR?4:0);
}
static int net_tls_status(int slot){return slot>=0&&slot<MAX_SOCKETS&&s_sockets[slot].sock&&s_sockets[slot].tls?1:-1;}
static void net_close(int slot){if(slot<0||slot>=MAX_SOCKETS||!s_sockets[slot].sock)return;s_net->close(s_sockets[slot].sock);s_sockets[slot].sock=NULL;s_sockets[slot].tls=false;}

static internet_archive_services_t s_services={
  .abi_version=PAX_ABI_VERSION,
  .display_get_size=display_get_size,.display_set_canvas=display_set_canvas,
  .display_flush=display_flush,.display_clear=display_clear,.display_write_frame_rgb565=display_write_rgb565,
  .display_write_frame_custom=display_write_frame,.display_write_rect=display_write_rect,
  .input_gamepad_read=input_gamepad_read,.input_l3_read=input_l3_read,
  .input_mouse_read=input_mouse_read,.input_mouse_scroll_read=input_mouse_scroll_read,
  .input_keyboard_read=input_keyboard_read,
  .file_open=file_open,.file_close=file_close,.file_read=file_read,.file_write=file_write,.file_seek=file_seek,.file_tell=file_tell,
  .mem_alloc=service_alloc,.mem_calloc=service_calloc,.mem_realloc=service_realloc,.mem_free=service_free,.mem_caps_alloc=service_caps_alloc,
  .log_printf=service_log,.delay_ms=service_delay,.get_time_us=service_time,
  .settings_rom_path_get=settings_rom_path_get,.settings_rom_path_set=settings_rom_path_set,
  .task_create=task_create,.task_delete=task_delete,.file_list_dir=file_list_dir,.file_mkdir=file_mkdir,
  .file_remove=file_remove,.file_rename=file_rename,.file_stat=file_stat,.ui_call_sync=ui_call_sync,
  .device_status_get=device_status_get,.net_ipv4=net_ipv4,.net_resolve=net_resolve,
  .net_tcp_connect=net_tcp_connect,.net_tcp_send=net_send,.net_tcp_recv=net_recv,.net_poll=net_poll,
  .net_tls_connect=net_tls_connect,.net_tls_status=net_tls_status,.net_tls_send=net_send,.net_tls_recv=net_tls_recv,
  .net_tls_close=net_close,.net_udp_close=net_close,.touch_read=touch_read,.touch_read_points=touch_read_points,
  .dir_open=dir_open,.dir_read=dir_read,.dir_close=dir_close,
  .archive_auth_set=archive_auth_set,.archive_auth_get=archive_auth_get,
  .archive_download_start=archive_download_start,
  .store_install_status=archive_download_status
};

int main(void)
{
  s_fs=papp_fs();s_net=papp_net();s_thread=papp_if_thrd();
  papp_disp_info_t info={0};if(papp_disp_info(&info)){s_width=info.width;s_height=info.height;}
  papp_surface_cfg_t cfg={.width=(uint16_t)s_width,.height=(uint16_t)s_height,
    .format=PAPP_PIXFMT_RGB565,.scale=PAPP_SCALE_FIT_ASPECT,.buffers=1};
  s_surface=papp_disp_surface_create(&cfg);if(!s_surface)return -1;
  int stride=0;s_frame=papp_disp_lock(s_surface,&stride);if(!s_frame||stride!=s_width){papp_disp_surface_destroy(s_surface);return -1;}
  if(s_thread)s_ui_lock=papp_mutex_create(true);
  s_archive_mutex=papp_mutex_create(false);
  int result=app_entry(&s_services);
  if(s_archive_thread){(void)papp_thread_join(s_archive_thread,PAPP_WAIT_FOREVER,NULL);s_archive_thread=NULL;}
  if(s_archive_mutex){papp_mutex_destroy(s_archive_mutex);s_archive_mutex=NULL;}
  for(int i=0;i<MAX_SOCKETS;i++)net_close(i);
  if(s_ui_lock)papp_mutex_destroy(s_ui_lock);
  papp_disp_surface_destroy(s_surface);s_surface=NULL;s_frame=NULL;
  return result;
}
