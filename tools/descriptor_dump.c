#include "descriptors.h"
#include <stdio.h>
static void dump(const char *name,const uint8_t *p,unsigned n)
{
    FILE *f=fopen(name,"w"); if(!f) return;
    for(unsigned i=0;i<n;i++) fprintf(f,"%02X%c",p[i],i+1==n?'\n':' ');
    fclose(f);
}
int main(int argc,char **argv)
{
    if(argc!=2) return 1;
    char path[1024];
    snprintf(path,sizeof(path),"%s_report.txt",argv[1]); dump(path,hid_report_descriptor,27);
    snprintf(path,sizeof(path),"%s_config.txt",argv[1]); descriptor_speed(1,2); dump(path,configuration_descriptor,CFG_LENGTH);
    snprintf(path,sizeof(path),"%s_fs_config.txt",argv[1]); descriptor_speed(0,2); dump(path,configuration_descriptor,CFG_LENGTH);
    return 0;
}
