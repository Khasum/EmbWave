#include "watch_launch.h"
#include "sampler.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

namespace embwave::watch {
namespace {
struct Fd {
    int fd;
    ~Fd() { if (fd>=0) close(fd); }
};

struct Identity {
    int parent = 0;
    std::string ticks, boot;
};

Identity identity(int pid) {
    std::ifstream file("/proc/"+std::to_string(pid)+"/stat");
    const std::string row((std::istreambuf_iterator<char>(file)), {});
    const auto paren=row.rfind(')');
    if (paren==row.npos) return {};
    std::istringstream in(row.substr(paren+1));
    Identity id;
    std::string token;
    in >> token >> id.parent;
    for (int field=5;field<22;++field) in >> token;
    in >> id.ticks;
    std::ifstream("/proc/sys/kernel/random/boot_id") >> id.boot;
    return id;
}

// Abstract namespace: no files in a shared writable directory, no TCP
// endpoint. Authentication is by kernel credentials on both ends.
struct Endpoint {
    sockaddr_un address{};
    socklen_t length=0;
    Endpoint(int pid,const Identity &id) {
        const auto key="embwave-watch-"+std::to_string(geteuid())+"-"+std::to_string(pid)+"-"+id.ticks+"-"+id.boot;
        if (id.ticks.empty() || id.boot.size()!=36 || key.size()+1>sizeof address.sun_path) return;
        address.sun_family=AF_UNIX;
        std::memcpy(address.sun_path+1,key.data(),key.size());
        length=offsetof(sockaddr_un,sun_path)+1+key.size();
    }
    sockaddr *addr() {return reinterpret_cast<sockaddr*>(&address);}
};

bool trusted(int fd,int requiredPid=0) {
    ucred peer{};
    socklen_t length=sizeof peer;
    return !getsockopt(fd,SOL_SOCKET,SO_PEERCRED,&peer,&length) && length==sizeof peer &&
           peer.uid==geteuid() && peer.pid>0 && (!requiredPid || peer.pid==requiredPid);
}

// Each direction is bounded, including when the SSH reader stops draining.
// No memory descriptors or arbitrary addresses are exchanged with the client.
struct Pipe {
    std::array<char,32768> bytes{};
    size_t pos=0, size=0;
    bool pending() const {return pos<size;}
    bool receive(int fd) {
        const auto n=read(fd,bytes.data(),bytes.size());
        if (n<0) return errno==EINTR || errno==EAGAIN;
        pos=0; size=size_t(n);
        return n>0;
    }
    bool sendTo(int fd) {
        const auto n=write(fd,bytes.data()+pos,size-pos);
        if (n<0) return errno==EINTR || errno==EAGAIN;
        pos+=size_t(n);
        return n>0;
    }
};
} // namespace

int relay(int pid,std::string_view ticks,std::string_view boot,volatile sig_atomic_t &stop) {
    const auto id=identity(pid);
    if (!id.parent || id.ticks!=ticks || id.boot!=boot) return -1;
    Endpoint name(pid,id);
    Fd server{socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0)};
    if (!name.length || server.fd<0 || connect(server.fd,name.addr(),name.length) ||
        !trusted(server.fd,id.parent)) return -1;
    const int flags=fcntl(STDOUT_FILENO,F_GETFL);
    if (flags<0 || fcntl(STDOUT_FILENO,F_SETFL,flags|O_NONBLOCK)<0) return 1;
    Pipe upstream,downstream;
    bool eof=false, orderly=false;
    std::string control;
    uint64_t deadline=monotonicNs()+20000000000ULL;
    while (!stop && monotonicNs()<deadline) {
        pollfd fds[]{
            {upstream.pending() ? -1 : STDIN_FILENO,POLLIN,0},
            {server.fd,short((downstream.pending()?0:POLLIN) | (upstream.pending()?POLLOUT:0)),0},
            {downstream.pending()?STDOUT_FILENO:-1,POLLOUT,0}
        };
        if (eof) {
            if (!downstream.pending()) break;
            fds[0].fd=fds[1].fd=-1;
        }
        const int n=poll(fds,3,250);
        if (n<0 && errno!=EINTR) break;
        if (n<=0) continue;
        if (fds[2].revents && !downstream.sendTo(STDOUT_FILENO)) break;
        if (!eof && !downstream.pending() && fds[1].revents&(POLLIN|POLLHUP|POLLERR)) {
            if (!downstream.receive(server.fd)) eof=true;
            else deadline=monotonicNs()+20000000000ULL;
        }
        if (eof) continue;
        if ((fds[1].revents&POLLOUT) && !upstream.sendTo(server.fd)) break;
        if (fds[0].revents) {
            if (!upstream.receive(STDIN_FILENO)) {orderly=true; break;}
            control.append(upstream.bytes.data(),upstream.size);
            if (control.find("STOP\n")!=control.npos) orderly=true;
            if (control.size()>4) control.erase(0,control.size()-4);
        }
    }
    fcntl(STDOUT_FILENO,F_SETFL,flags);
    return (orderly || stop) ? 0 : 1;
}

int launch(char **command,Serve serve,volatile sig_atomic_t &stop,void (*signals)()) {
    if (geteuid()!=getuid() || getegid()!=getgid()) return 1;
    int ready[2];
    if (pipe2(ready,O_CLOEXEC)) return 1;
    const auto pid=fork();
    if (pid<0) return 1;
    if (!pid) {
        close(ready[0]);
        execvp(command[0],command);
        const int err=errno;
        const auto n=write(ready[1],&err,sizeof err);
        (void)n;
        _exit(127);
    }
    close(ready[1]);
    signals();
    int err=0, status=0;
    ssize_t n;
    do {n=read(ready[0],&err,sizeof err);} while (n<0 && errno==EINTR);
    close(ready[0]);
    if (n) {
        std::fprintf(stderr,"EmbWave Watch: exec failed (%d)\n",err);
        waitpid(pid,&status,0);
        return 127;
    }
    const auto id=identity(pid);
    Endpoint name(pid,id);
    Fd listener{socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0)};
    const bool online=name.length && listener.fd>=0 &&
                      !bind(listener.fd,name.addr(),name.length) && !listen(listener.fd,1);
    if (online) std::fprintf(stderr,"EmbWave Watch PID %d\n",pid);
    else std::fputs("EmbWave Watch unavailable; target continues normally\n",stderr);
    for (;;) {
        const auto done=waitpid(pid,&status,WNOHANG);
        if (done==pid) return WIFEXITED(status) ? WEXITSTATUS(status) : 128+WTERMSIG(status);
        if (done<0 && errno!=EINTR) return 1;
        if (stop) {
            // A signal addressed to the local launcher is independent of
            // the Watch channel. Closing a viewer never sends a signal.
            const int sig=stop;
            stop=0;
            kill(pid,sig);
        }
        pollfd request{online?listener.fd:-1,POLLIN,0};
        if (poll(&request,1,100)<=0 || !(request.revents&POLLIN)) continue;
        Fd client{accept4(listener.fd,nullptr,nullptr,SOCK_CLOEXEC|SOCK_NONBLOCK)};
        if (client.fd<0 || !trusted(client.fd)) continue;
        try { serve(pid,id.ticks,id.boot,client.fd); }
        catch (const std::exception &) { /* Only this observation ended. */ }
    }
}
} // namespace embwave::watch
