/* Things declared here do not depend on host OS includes */

struct HostInterface;

extern unsigned int SupervisorCount;
extern struct HostInterface *HostIFace;

unsigned int krnGetPageSize(void *libc);
int core_Start(void *libc);

/* Our own add-ons to KernelBase */
struct UnixKernelBase
{
    struct KernelBase kb;
    unsigned int      SupervisorCount;
};

#define UKB(base) ((struct UnixKernelBase *)base)

#ifdef AROS_LINUX_HOSTED_IPI
extern unsigned int hosted_cpu_local;
extern unsigned int hosted_check_stack;
void core_CheckSignalStack(const void *address);
BOOL cpu_SetupLocalAccounting(void);
unsigned int *core_LocalSupervisor(void);
#define SUPERVISOR_COUNT(base) (*(__atomic_load_n(&hosted_cpu_local, __ATOMIC_ACQUIRE) ? \
    core_LocalSupervisor() : &UKB(base)->SupervisorCount))
#else
#define SUPERVISOR_COUNT(base) (UKB(base)->SupervisorCount)
#endif

#ifdef AROS_NO_ATOMIC_OPERATIONS

#define SUPERVISOR_ENTER SUPERVISOR_COUNT(KernelBase)++
#define SUPERVISOR_LEAVE SUPERVISOR_COUNT(KernelBase)--

#else

#define SUPERVISOR_ENTER AROS_ATOMIC_INC(SUPERVISOR_COUNT(KernelBase))
#define SUPERVISOR_LEAVE AROS_ATOMIC_DEC(SUPERVISOR_COUNT(KernelBase))

#endif
