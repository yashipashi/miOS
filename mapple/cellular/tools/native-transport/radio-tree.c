#include <mach/mach.h>
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
#include <string.h>
extern mach_port_t IORegistryEntryFromPath(mach_port_t,const char *);
extern kern_return_t IORegistryCreateIterator(mach_port_t,const char *,uint32_t,mach_port_t *);
extern mach_port_t IOIteratorNext(mach_port_t);
extern kern_return_t IOObjectGetClass(mach_port_t,char *);
extern kern_return_t IORegistryEntryGetNameInPlane(mach_port_t,const char *,char *);
extern kern_return_t IORegistryEntryGetPath(mach_port_t,const char *,char *);
extern kern_return_t IOObjectRelease(mach_port_t);
int main(void) {
    const char *plane="IODeviceTree";
    mach_port_t root=IORegistryEntryFromPath(0,"IODeviceTree:/baseband");
    printf("/baseband direct lookup %s\n",root?"found":"missing");
    if(root) IOObjectRelease(root);
    mach_port_t it=0,obj;
    if(IORegistryCreateIterator(0,plane,1,&it)) return 1;
    unsigned seen=0,matched=0;
    while((obj=IOIteratorNext(it))) {
        char name[128]={},cls[128]={},path[512]={};
        if(!IORegistryEntryGetNameInPlane(obj,plane,name) && strstr(name,"baseband")) {
            IOObjectGetClass(obj,cls);
            IORegistryEntryGetPath(obj,plane,path);
            printf("radio tree entry %s class %s\n",path,cls);
            if(!strcmp(name,"baseband")) matched++;
        }
        seen++;
        IOObjectRelease(obj);
    }
    IOObjectRelease(it);
    printf("recursive hardware scan visited %u entries, %u named baseband\n",seen,matched);
    return matched!=1;
}
