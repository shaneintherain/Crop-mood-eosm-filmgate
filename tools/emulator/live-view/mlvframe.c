/* mlvframe: one frame of an MLV clip -> 16-bit PGM of raw values (Bayer, as the sensor gives)
 * usage: mlvframe CLIP.MLV FRAME OUT.pgm   (prints width height black white bpp)
 * Uses MLV App's LJ92 decoder for compressed clips; uncompressed 10/12/14-bit are unpacked. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "lj92.h"
static uint32_t u32(const uint8_t *p){return p[0]|p[1]<<8|p[2]<<16|(uint32_t)p[3]<<24;}
static uint16_t u16(const uint8_t *p){return p[0]|p[1]<<8;}
int main(int argc, char **argv)
{
    if (argc < 4) { fprintf(stderr, "usage\n"); return 1; }
    FILE *f = fopen(argv[1], "rb"); if (!f) { perror(argv[1]); return 1; }
    int want = atoi(argv[2]);
    uint8_t hdr[16]; int W=0,H=0,bpp=14,black=0,white=0,klass=0;
    long pos = 0;
    while (fread(hdr,1,16,f) == 16)
    {
        uint32_t size = u32(hdr+4);
        if (size < 16) break;
        uint8_t *b = malloc(size); memcpy(b,hdr,16);
        if (fread(b+16,1,size-16,f) != size-16) { free(b); break; }
        if (!memcmp(b,"MLVI",4)) klass = u16(b+32);
        else if (!memcmp(b,"RAWI",4)) { W=u16(b+16); H=u16(b+18); bpp=u32(b+44); black=u32(b+48); white=u32(b+52); }
        else if (!memcmp(b,"VIDF",4) && (int)u32(b+16) == want)
        {
            uint32_t fs = u32(b+28); uint8_t *d = b+32+fs; int len = size-32-fs;
            uint16_t *px = calloc((size_t)W*H, 2);
            if (klass & 0x20)
            {
                int w,h,bd,comp=1; lj92 lj;
                if (lj92_open(&lj,d,len,&w,&h,&bd,&comp) || lj92_decode(lj,px,w*h*comp,0,NULL,0)) { fprintf(stderr,"lj92 error\n"); return 1; }
                lj92_close(lj);
            }
            else
            {
                /* little-endian 16-bit words, bits packed MSB-first within the word stream (ML raw) */
                uint64_t acc=0; int nb=0; size_t k=0;
                for (size_t i=0;i<(size_t)W*H;i++)
                {
                    while (nb < bpp) { acc = (acc<<16) | u16(d+k); k+=2; nb+=16; }
                    px[i] = (acc >> (nb-bpp)) & ((1<<bpp)-1); nb -= bpp;
                }
            }
            FILE *o = fopen(argv[3],"wb"); fprintf(o,"P5\n%d %d\n65535\n",W,H);
            for (size_t i=0;i<(size_t)W*H;i++){ fputc(px[i]>>8,o); fputc(px[i]&255,o);} fclose(o);
            printf("%d %d %d %d %d\n",W,H,black,white,bpp);
            return 0;
        }
        free(b);
    }
    fprintf(stderr,"frame %d not found\n",want); return 1;
}
