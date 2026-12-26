/* The CE standard formatter brings in floating point and a large
 * format parser. Keep the UI's small, fixed set of conversions local.
 * %s %c %u %lu %d %02X %04X, all with literal formats. */
#include <stdarg.h>
static void ui_format(char *p,const char *fmt,...) __attribute__((format(printf,2,3)));
static void ui_format(char *p,const char *fmt,...){
    va_list ap;
    va_start(ap,fmt);
    while(*fmt){
        if(*fmt!='%'){*p++=*fmt++;continue;}
        ++fmt;
        if(*fmt=='s'){
            const char *s=va_arg(ap,const char *);
            while(*s)*p++=*s++;
        }else if(*fmt=='c'){
            *p++=va_arg(ap,int);
        }else if(*fmt=='0'){
            unsigned width=fmt[1]-'0',v=va_arg(ap,unsigned);
            fmt+=2;
            while(width)*p++="0123456789ABCDEF"[(v>>(4*--width))&15];
        }else{
            unsigned long v;
            if(*fmt=='l'){++fmt;v=va_arg(ap,unsigned long);}
            #if !COMPACT_HUD
            else if(*fmt=='d'){
                int i=va_arg(ap,int);
                v=i;
                if(i<0){*p++='-';v=0UL-v;}
            }
            #endif
            else v=va_arg(ap,unsigned);
            char digits[3*sizeof v],*end=digits;
            do{*end++='0'+v%10;v/=10;}while(v);
            while(end!=digits)*p++=*--end;
        }
        ++fmt;
    }
    *p=0;va_end(ap);
}
