#include <sched.h>
#include <sys/prctl.h>

const char *version = "$VER:" VDATE;

int mduke3d_wrapper_run(int argc, char *argv[]);

int main(int argc, char *argv[])
{
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(1, &set);
    sched_setaffinity(0, sizeof(set), &set);

    prctl(PR_SET_NAME, "Mister_duke3d", 0, 0, 0);

    return mduke3d_wrapper_run(argc, argv);
}
