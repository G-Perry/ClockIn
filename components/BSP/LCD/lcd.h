/**
 ****************************************************************************************************
 * @file        lcd.h
 * @author      姝ｇ偣鍘熷瓙鍥㈤槦(ALIENTEK)
 * @version     V1.0
 * @date        2023-08-26
 * @brief       SPI LCD(MCU灞? 椹卞姩浠ｇ爜
 *              鏀寔椹卞姩IC鍨嬪彿鍖呮嫭:ILI9341绛?
 *
 * @license     Copyright (c) 2020-2032, 骞垮窞甯傛槦缈肩數瀛愮鎶€鏈夐檺鍏徃
 ****************************************************************************************************
 * @attention
 *
 * 瀹為獙骞冲彴:姝ｇ偣鍘熷瓙 ESP32-S3 寮€鍙戞澘
 * 鍦ㄧ嚎瑙嗛:www.yuanzige.com
 * 鎶€鏈鍧?www.openedv.com
 * 鍏徃缃戝潃:www.alientek.com
 * 璐拱鍦板潃:openedv.taobao.com
 *
 ****************************************************************************************************
 */

#ifndef __LCD_H__
#define __LCD_H__

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "xl9555.h"
#include "spi.h"


/* 寮曡剼瀹氫箟 */
#define LCD_NUM_WR      GPIO_NUM_40
#define LCD_NUM_CS      GPIO_NUM_21

/* IO鎿嶄綔 */
#define LCD_WR(x)       do{ x ? \
                            (gpio_set_level(LCD_NUM_WR, 1)):    \
                            (gpio_set_level(LCD_NUM_WR, 0));    \
                        }while(0)

#define LCD_CS(x)       do{ x ? \
                            (gpio_set_level(LCD_NUM_CS, 1)):    \
                            (gpio_set_level(LCD_NUM_CS, 0));    \
                        }while(0)

#define LCD_PWR(x)       do{ x ? \
                            (xl9555_pin_write(SLCD_PWR_IO, 1)): \
                            (xl9555_pin_write(SLCD_PWR_IO, 0)); \
                        }while(0)

#define LCD_RST(x)       do{ x ? \
                            (xl9555_pin_write(SLCD_RST_IO, 1)): \
                            (xl9555_pin_write(SLCD_RST_IO, 0)); \
                        }while(0)

/* 甯哥敤棰滆壊鍊?*/
#define WHITE           0xFFFF      /* 鐧借壊 */
#define BLACK           0x0000      /* 榛戣壊 */
#define RED             0xF800      /* 绾㈣壊 */
#define GREEN           0x07E0      /* 缁胯壊 */
#define BLUE            0x001F      /* 钃濊壊 */ 
#define MAGENTA         0XF81F      /* 鍝佺孩鑹?绱孩鑹?= BLUE + RED */
#define YELLOW          0XFFE0      /* 榛勮壊 = GREEN + RED */
#define CYAN            0X07FF      /* 闈掕壊 = GREEN + BLUE */  

/* 闈炲父鐢ㄩ鑹?*/
#define BROWN           0XBC40      /* 妫曡壊 */
#define BRRED           0XFC07      /* 妫曠孩鑹?*/
#define GRAY            0X8430      /* 鐏拌壊 */ 
#define DARKBLUE        0X01CF      /* 娣辫摑鑹?*/
#define LIGHTBLUE       0X7D7C      /* 娴呰摑鑹?*/ 
#define GRAYBLUE        0X5458      /* 鐏拌摑鑹?*/ 
#define LIGHTGREEN      0X841F      /* 娴呯豢鑹?*/  
#define LGRAY           0XC618      /* 娴呯伆鑹?PANNEL),绐椾綋鑳屾櫙鑹?*/ 
#define LGRAYBLUE       0XA651      /* 娴呯伆钃濊壊(涓棿灞傞鑹? */ 
#define LBBLUE          0X2B12      /* 娴呮钃濊壊(閫夋嫨鏉＄洰鐨勫弽鑹? */ 

/* 鎵弿鏂瑰悜瀹氫箟 */
#define L2R_U2D         0           /* 浠庡乏鍒板彸,浠庝笂鍒颁笅 */
#define L2R_D2U         1           /* 浠庡乏鍒板彸,浠庝笅鍒颁笂 */
#define R2L_U2D         2           /* 浠庡彸鍒板乏,浠庝笂鍒颁笅 */
#define R2L_D2U         3           /* 浠庡彸鍒板乏,浠庝笅鍒颁笂 */
#define U2D_L2R         4           /* 浠庝笂鍒颁笅,浠庡乏鍒板彸 */
#define U2D_R2L         5           /* 浠庝笂鍒颁笅,浠庡彸鍒板乏 */
#define D2U_L2R         6           /* 浠庝笅鍒颁笂,浠庡乏鍒板彸 */
#define D2U_R2L         7           /* 浠庝笅鍒颁笂,浠庡彸鍒板乏 */

#define DFT_SCAN_DIR    L2R_U2D     /* 榛樿鐨勬壂鎻忔柟鍚?*/

/* 灞忓箷閫夋嫨 */
#define LCD_320X240     0
#define LCD_240X240     1



/* LCD淇℃伅缁撴瀯浣?*/
typedef struct _lcd_obj_t
{
    uint16_t        width;          /* 瀹藉害 */
    uint16_t        height;         /* 楂樺害 */
    uint8_t         dir;            /* 妯睆杩樻槸绔栧睆鎺у埗锛?锛岀珫灞忥紱1锛屾í灞忋€?*/
    uint16_t        wramcmd;        /* 寮€濮嬪啓gram鎸囦护 */
    uint16_t        setxcmd;        /* 璁剧疆x鍧愭爣鎸囦护 */
    uint16_t        setycmd;        /* 璁剧疆y鍧愭爣鎸囦护 */
    uint16_t        wr;             /* 鍛戒护/鏁版嵁IO */
    uint16_t        cs;             /* 鐗囬€塈O */
} lcd_obj_t;

/* LCD缂撳瓨澶у皬璁剧疆锛屼慨鏀规鍊兼椂璇锋敞鎰忥紒锛侊紒锛佷慨鏀硅繖涓や釜鍊兼椂鍙兘浼氬奖鍝嶄互涓嬪嚱鏁?lcd_clear/lcd_fill/lcd_draw_line */
#define LCD_TOTAL_BUF_SIZE      (320 * 240 * 2)
#define LCD_BUF_SIZE            15360

/* 瀵煎嚭鐩稿叧鍙橀噺 */
extern lcd_obj_t lcd_self;
extern uint8_t lcd_buf[LCD_BUF_SIZE];

/* 鍑芥暟澹版槑 */
void lcd_init(void);                                                                                                    /* 鍒濆鍖朙CD */
void lcd_clear(uint16_t color);                                                                                         /* 娓呭睆鍑芥暟 */
void lcd_scan_dir(uint8_t dir);                                                                                         /* 璁剧疆LCD鐨勮嚜鍔ㄦ壂鎻忔柟鍚?*/
void lcd_write_data(const uint8_t *data, int len);                                                                      /* 鍙戦€佹暟鎹埌LCD */
void lcd_write_data16(uint16_t data);                                                                                   /* 鍙戦€?6浣嶆暟鎹埌LCD */
void lcd_set_cursor(uint16_t xpos, uint16_t ypos);                                                                      /* 璁剧疆鍏夋爣鐨勪綅缃?*/
void lcd_set_window(uint16_t xstar, uint16_t ystar,uint16_t xend,uint16_t yend);                                        /* 璁剧疆绐楀彛澶у皬 */
void lcd_fill(uint16_t sx, uint16_t sy, uint16_t ex, uint16_t ey, uint16_t color);                                      /* 鍦ㄦ寚瀹氬尯鍩熷唴濉厖鍗曚釜棰滆壊 */
void lcd_show_num(uint16_t x, uint16_t y, uint32_t num, uint8_t len, uint8_t size, uint16_t color);                     /* 鏄剧ずlen涓暟瀛?*/
void lcd_show_xnum(uint16_t x, uint16_t y, uint32_t num, uint8_t len, uint8_t size, uint8_t mode, uint16_t color);      /* 鎵╁睍鏄剧ずlen涓暟瀛?*/
void lcd_show_string(uint16_t x, uint16_t y, uint16_t width, uint16_t height, uint8_t size, char *p, uint16_t color);   /* 鏄剧ず瀛楃涓?*/
void lcd_draw_rectangle(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1,uint16_t color);                             /* 鐢讳竴涓煩褰?*/
void lcd_draw_hline(uint16_t x, uint16_t y, uint16_t len, uint16_t color);                                              /* 鐢绘按骞崇嚎 */
void lcd_draw_line(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2,uint16_t color);                                  /* 鐢荤嚎鍑芥暟(鐩寸嚎銆佹枩绾? */
void lcd_draw_pixel(uint16_t x, uint16_t y, uint16_t color);                                                            /* 缁樼敾涓€涓儚绱犵偣 */
void lcd_show_char(uint16_t x, uint16_t y, uint8_t chr, uint8_t size, uint8_t mode, uint16_t color);                    /* 鍦ㄦ寚瀹氫綅缃樉绀轰竴涓瓧绗?*/

#endif

