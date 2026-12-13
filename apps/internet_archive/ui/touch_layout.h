#pragma once
/* Physical pixels, independent of the legacy logical UI scale. */
#define TOUCH_TARGET_MIN 48
#define TOUCH_GAP_MIN 12
static int touch_at_least(int value,int minimum){return value<minimum ? minimum:value;}
static int touch_target_min_for_width(int width)
{
  int minimum = width * 4 / 100;
  if (minimum < 24) minimum = 24;
  if (minimum > TOUCH_TARGET_MIN) minimum = TOUCH_TARGET_MIN;
  return minimum;
}
static int touch_gap_min_for_target(int minimum)
{
  int gap = minimum / 4;
  if (gap < 7) gap = 7;
  if (gap > TOUCH_GAP_MIN) gap = TOUCH_GAP_MIN;
  return gap;
}
static int touch_keyboard_height(int height,int scaled)
{
  int desired=touch_at_least(scaled,224),limit=height/2;
  return desired>limit ? limit:desired;
}
static int touch_settings_step(int original,bool stacked,int minimum,int gap)
{ return touch_at_least(original,minimum+gap)+(stacked ? 36:0); }
