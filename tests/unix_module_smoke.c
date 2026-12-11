#include <stdio.h>
#include <obs.h>
#include <obs-module.h>
#include "tally-unix.h"
int main(int argc,char **argv)
{
    if(argc!=3)return 1;
    if(!obs_startup("en-US",NULL,NULL))return 2;
    obs_module_t *module=NULL;
    if(obs_open_module(&module,argv[1],argv[2])!=MODULE_SUCCESS||!module)return 3;
    if(!obs_init_module(module))return 4;
    const char *name=obs_get_module_name(module);
    if(!name||name[0]!='O')return 5;
    puts("Verified native OBS module loads without opening UI or starting server.");
    fflush(stdout);
    obs_shutdown();return 0;
}
