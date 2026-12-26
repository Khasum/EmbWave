// Ordinary target. There is no collector header or registration code here.
namespace app {
enum class Phase : unsigned char { Idle = 0, Running = 1 };
using Sample = volatile short;
struct Frame {
    double time;
    Sample channels[2][3];
    bool gate;
    Phase phase;
    unsigned flags : 3;
    int *ptr;
    static long stamp;
};
long Frame::stamp = 42;
volatile Frame frames[2]{};
}

static volatile float bias = -0.5f;
thread_local int perThread = 7;
volatile int many[130]{};

int main(int argc, char **) {
    int local = bias;
    if (argc == 1) {
        static volatile int tick = 1;
        local += tick;
    } else {
        static volatile int tick = 2;
        local += tick;
    }
    return local + app::frames[0].gate + perThread + many[0];
}
