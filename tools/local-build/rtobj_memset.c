/* small memset for the helper library (link order), local clang builds only */
typedef unsigned int size_t;
void *memset(void *d, int c, size_t n)
{
    volatile unsigned char *p = d;
    while (n--) *p++ = (unsigned char)c;
    return d;
}
