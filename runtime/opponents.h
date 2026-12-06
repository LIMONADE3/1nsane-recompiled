/* More AI opponents (opponents.c). */
#pragma once

void opponents_init(void);
void opponents_menus_init(void);         /* after enhanced_init: the championship setup's OPPONENTS line */
void opponents_options(void);             /* the Enhanced page changed the option */
void opponents_net_more(int on);           /* netai.c: a network race may have more than 8 cars (bigger tables) */
