#include <stdio.h>
#include "plawin.h"
int main(int c,char**v){if(c<2)return 2;static char o[65536];int r=plawin_run(v[1],o,sizeof o);fputs(o,stdout);printf("exit=%d\n",r);return 0;}
