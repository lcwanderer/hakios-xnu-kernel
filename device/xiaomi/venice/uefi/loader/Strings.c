#include <stdint.h>
#include <stddef.h>
void *memchr(const void *a,int c,size_t n) {
    const uint8_t *s=a;
    for(size_t i=0;i<n;i++)if(s[i]==(uint8_t)c)return (void *)(s+i);
    return NULL;
}
size_t strlen(const char *s) {size_t i=0;while(s[i])++i;return i;}
size_t strnlen(const char *s,size_t n) {size_t i=0;while(i<n&&s[i])++i;return i;}
char *strrchr(const char *s,int c) {
    const char *r=NULL;
    do {if(*s==(char)c)r=s;} while(*s++);
    return (char *)r;
}
