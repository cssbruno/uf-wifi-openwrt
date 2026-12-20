// SPDX-License-Identifier: MIT
// Run the OpenWrt services with a private root and no administrative uid.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/sysmacros.h>
#include <unistd.h>
static int fail(const char *s) { perror(s); return 1; }
static int device(const char *name, unsigned minor_num) {
    struct stat s;
    dev_t dev=makedev(1,minor_num);
    if(mknod(name,S_IFCHR|0666,dev) && errno!=EEXIST) return -1;
    return lstat(name,&s) || !S_ISCHR(s.st_mode) || s.st_rdev!=dev;
}
int main(int argc, char **argv) {
    struct statfs fs;
    struct stat st;
    if(argc!=2 || (strcmp(argv[1],"serve") && strcmp(argv[1],"status") &&
       strcmp(argv[1],"test") && strcmp(argv[1],"stop"))) return 2;
    if(geteuid()!=0 || statfs(".",&fs) || fs.f_type!=0x01021994 ||
       stat(".",&st) || st.st_uid || (st.st_mode&077) ||
       lstat("root",&st) || !S_ISDIR(st.st_mode) || st.st_uid || (st.st_mode&022))
        return fail("expected a private stock tmpfs directory");
    if(chroot("root") || chdir("/")) return fail("chroot");
    umask(0);
    if(device("/dev/null",3) || device("/dev/urandom",9)) return fail("dev");
    umask(0077);
    if(chown("/tmp",65534,65534) || chown("/run",65534,65534)) return fail("run");
    int fd=open("/dev/null", O_RDONLY);
    if(fd<0 || dup2(fd,0)<0) return fail("stdin");
    for(int i=3;i<1024;i++) close(i);
    if(setgroups(0,NULL) || setgid(65534) || setuid(65534) || getuid()!=65534 ||
       prctl(PR_SET_NO_NEW_PRIVS,1,0,0,0)) return fail("drop privileges");
    /* Do not retain an administrative login or its controlling terminal. */
    if(!strcmp(argv[1],"serve")) {
        if (getpid()==getpgrp()) {
            pid_t child=fork();
            if(child<0) return fail("fork");
            if(child>0) return 0;
        }
        if(setsid()<0) return fail("setsid");
    }
    char *args[]={"/bin/sh","/uf-init",argv[1],NULL};
    char *env[]={"PATH=/usr/bin:/bin:/sbin","HOME=/tmp","LC_ALL=C",NULL};
    execve(args[0],args,env);
    return fail("execve");
}
