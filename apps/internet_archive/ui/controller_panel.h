// SPDX-License-Identifier: MIT
#pragma once
#include "pax_controller_remap.h"
/* All widget access stays on the LVGL host. File requests are consumed by the
 * launcher task/IO worker; no SD/NVS write runs in an LVGL callback. */
static lv_obj_t *controller_root,*controller_prompt,*controller_status,*controller_save;
static pax_controller_map_t controller_draft;
static int controller_step,controller_command;
static bool controller_armed,controller_saving;
static uint32_t controller_used;
static const char *controller_names[]={"UP","RIGHT","DOWN","LEFT","SELECT","START","A","B","X","Y","L","R"};
static void controller_render(void){
 if(!controller_root)return;
 if(controller_step<PAX_CONTROLLER_BUTTONS)
  lv_label_set_text_fmt(controller_prompt,"%d / %d: Press the button for %s",controller_step+1,PAX_CONTROLLER_BUTTONS,controller_names[controller_step]);
 else lv_label_set_text(controller_prompt,"Mapping complete. Tap SAVE to apply.");
 if(controller_step==PAX_CONTROLLER_BUTTONS && !controller_saving)lv_obj_clear_state(controller_save,LV_STATE_DISABLED);
 else lv_obj_add_state(controller_save,LV_STATE_DISABLED);
}
static void controller_close(void){if(controller_root)lv_obj_delete(controller_root);controller_root=NULL;controller_command=0;}
static void controller_click(lv_event_t *e){
 int action=(int)(intptr_t)lv_event_get_user_data(e);
 if(controller_saving)return;
 if(action==0){controller_close();return;}
 if(action==1 && controller_step<PAX_CONTROLLER_BUTTONS){controller_draft.source[controller_step++]=PAX_CONTROLLER_UNBOUND;controller_armed=false;}
 if(action==2){pax_controller_defaults(&controller_draft);controller_step=PAX_CONTROLLER_BUTTONS;controller_used=0;}
 if(action==3 && controller_step==PAX_CONTROLLER_BUTTONS){controller_command=1;controller_saving=true;lv_label_set_text(controller_status,"Saving controller profile...");}
 controller_render();
}
static void controller_tick(const pax_controller_status_t *s,int result){
 if(!controller_root)return;
 if(result || s->map.magic!=PAX_CONTROLLER_MAGIC){controller_saving=false;controller_render();lv_label_set_text(controller_status,"Controller setup requires updated PAX firmware.");return;}
 if(controller_saving){
  if(s->pending)return;
  controller_saving=false;
  if(s->save_failed || memcmp(&s->map,&controller_draft,sizeof(s->map)))lv_label_set_text(controller_status,"Could not save. Try SAVE again.");
  else {lv_label_set_text(controller_status,"Saved. Applies to USB and Bluetooth controller buttons.");controller_step=PAX_CONTROLLER_BUTTONS;}
  controller_render();return;
 }
 if(controller_step>=PAX_CONTROLLER_BUTTONS)return;
 uint32_t raw=s->raw&((1U<<PAX_CONTROLLER_BUTTONS)-1);
 if(!raw){controller_armed=true;return;}
 if(!controller_armed)return;
 controller_armed=false;
 if(raw&(raw-1)){lv_label_set_text(controller_status,"Press one button at a time, then release it.");return;}
 if(raw&controller_used){lv_label_set_text(controller_status,"That button is already assigned. Choose another or SKIP.");return;}
 unsigned n=0;while(!(raw&(1U<<n)))n++;
 controller_draft.source[controller_step++]=n;controller_used|=raw;
 lv_label_set_text(controller_status,"Release the button before the next step. SKIP leaves a control unmapped.");controller_render();
}
static void controller_open(void){
 controller_close();controller_step=0;controller_used=0;controller_armed=false;controller_saving=false;pax_controller_defaults(&controller_draft);
 controller_root=lv_obj_create(lv_screen_active());lv_obj_set_size(controller_root,lv_pct(100),lv_pct(100));lv_obj_center(controller_root);
 lv_obj_set_style_bg_color(controller_root,lv_color_hex(0x101827),0);lv_obj_set_style_bg_opa(controller_root,LV_OPA_COVER,0);
 lv_obj_set_style_pad_all(controller_root,16,0);lv_obj_clear_flag(controller_root,LV_OBJ_FLAG_SCROLLABLE);
 lv_obj_t *title=lv_label_create(controller_root);lv_label_set_text(title,"CONTROLLER SETUP");lv_obj_set_style_text_font(title,&lv_font_montserrat_20,0);lv_obj_set_style_text_color(title,lv_color_hex(0xffffff),0);
 controller_prompt=lv_label_create(controller_root);lv_obj_set_pos(controller_prompt,0,56);lv_obj_set_width(controller_prompt,lv_pct(100));lv_label_set_long_mode(controller_prompt,LV_LABEL_LONG_WRAP);lv_obj_set_style_text_font(controller_prompt,&lv_font_montserrat_20,0);lv_obj_set_style_text_color(controller_prompt,lv_color_hex(0xffffff),0);
 controller_status=lv_label_create(controller_root);lv_obj_set_pos(controller_status,0,128);lv_obj_set_width(controller_status,lv_pct(100));lv_label_set_long_mode(controller_status,LV_LABEL_LONG_WRAP);lv_obj_set_style_text_font(controller_status,&lv_font_montserrat_20,0);lv_obj_set_style_text_color(controller_status,lv_color_hex(0xb8c9df),0);
 lv_label_set_text(controller_status,"Shared button/D-pad profile for controllers. Keyboard, mouse, board buttons and pointer sticks stay unchanged. Release all buttons to begin.");
 const char *names[]={"CANCEL","SKIP","DEFAULTS","SAVE"};
 for(int i=0;i<4;i++){
  lv_obj_t *b=lv_button_create(controller_root);lv_obj_set_size(b,lv_pct(23),56);lv_obj_align(b,LV_ALIGN_BOTTOM_LEFT,i*(lv_obj_get_width(lv_screen_active())-32)/4,0);
  lv_obj_add_event_cb(b,controller_click,LV_EVENT_CLICKED,(void*)(intptr_t)i);
  lv_obj_t *l=lv_label_create(b);lv_label_set_text(l,names[i]);lv_obj_set_style_text_font(l,&lv_font_montserrat_20,0);lv_obj_center(l);if(i==3)controller_save=b;
 }controller_render();
}
