#pragma once
static inline void objc_msgSend(void){}
typedef void *id; typedef void *SEL; typedef void *Class;
static inline void *sel_registerName(const char *n){(void)n;return 0;}
static inline void *objc_getClass(const char *n){(void)n;return 0;}
