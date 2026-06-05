#include <sched.h>
#include <sys/prctl.h>

const char *version = "$VER:" VDATE;

int mDN3D_wrapper_run(int argc, char *argv[]);

int main(int argc, char *argv[])
{
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(1, &set);
    sched_setaffinity(0, sizeof(set), &set);

    prctl(PR_SET_NAME, "MiSTer_DN3D", 0, 0, 0);

    return mDN3D_wrapper_run(argc, argv);
}
