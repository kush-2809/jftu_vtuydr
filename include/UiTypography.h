#pragma once
#include "SmartTankState.h"
#include <LGFX_TFT_eSPI.hpp>

// One visual language across menus and information pages:
// Font2 for labels/body, Font4 for prominent values, Font7 only for clock.
// Restore the 6x8 pixel default for legacy small controls where geometry
// is tightly packed, so adopting a readable font never overflows a page.
inline void uiFontBody(){ canvas.setFont(&fonts::Font2); canvas.setTextSize(1); }
inline void uiFontLarge(){ canvas.setFont(&fonts::Font4); canvas.setTextSize(1); }
inline void uiFontClassic(){ canvas.setFont(&fonts::Font0); canvas.setTextSize(1); }
inline String uiFitFontText(String text,int maxWidth) {
  if(maxWidth<=0)return "";
  while(text.length()>1 && canvas.textWidth(text)>maxWidth)text.remove(text.length()-1);
  return text;
}
