#include "point_snapshot.h"
#include "watch_symbols.h"

#if __has_include(<elfutils/libdw.h>) && __has_include(<dwarf.h>) && !defined(EMBWAVE_NO_DW)
#include <asm/perf_regs.h>
#include <dlfcn.h>
#include <dwarf.h>
#include <elfutils/libdw.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <stdexcept>

namespace embwave::point {
namespace {
using std::string;
using std::to_string;

// Keep the minimum monitor/point runtime independent of elfutils. Use the
// declarations from the target SDK, and only resolve the ABI for LOCALS.
struct Library {
    void *handle=dlopen("libdw.so.1",RTLD_NOW|RTLD_LOCAL);
    ~Library() {if (handle) dlclose(handle);}
};
struct Api {
    Library lib;
    template<class T> T resolve(const char *name) const {
        if (lib.handle) if (auto p=dlsym(lib.handle,name)) return reinterpret_cast<T>(p);
        throw std::runtime_error("设备缺少兼容的 libdw.so.1，请安装 elfutils 运行库。仍可记录命中事件。");
    }
#define LOAD(sym) decltype(&::sym) sym=resolve<decltype(&::sym)>(#sym)
    LOAD(elf_version);
    LOAD(elf_begin);
    LOAD(elf_end);
    LOAD(dwarf_begin);
    LOAD(dwarf_end);
    LOAD(dwarf_addrdie);
    LOAD(dwarf_nextcu);
    LOAD(dwarf_offdie);
    LOAD(dwarf_getscopes);
    LOAD(dwarf_child);
    LOAD(dwarf_siblingof);
    LOAD(dwarf_tag);
    LOAD(dwarf_diename);
    LOAD(dwarf_attr);
    LOAD(dwarf_attr_integrate);
    LOAD(dwarf_formref_die);
    LOAD(dwarf_formudata);
    LOAD(dwarf_peel_type);
    LOAD(dwarf_bytesize);
    LOAD(dwarf_getlocation_addr);
    LOAD(dwarf_getcfi);
    LOAD(dwarf_getcfi_elf);
    LOAD(dwarf_cfi_end);
    LOAD(dwarf_cfi_addrframe);
    LOAD(dwarf_frame_cfa);
    LOAD(dwarf_decl_line);
    LOAD(dwarf_getsrc_die);
    LOAD(dwarf_lineno);
    LOAD(dwarf_linesrc);
    LOAD(dwarf_decl_file);
#undef LOAD
};
struct Fd {int owned; ~Fd(){close(owned);}};

uint64_t linkPc(int fd,uint64_t offset) {
    Elf64_Ehdr eh{};
    if (pread(fd,&eh,sizeof(eh),0)!=sizeof(eh) || eh.e_phnum>1024 ||
        eh.e_phentsize!=sizeof(Elf64_Phdr) || eh.e_phoff>INT64_MAX-sizeof(Elf64_Phdr)*1024)
        throw std::runtime_error("无法读取可执行加载段");
    std::optional<uint64_t> pc;
    for (unsigned i=0;i<eh.e_phnum;++i) {
        Elf64_Phdr p{};
        if (pread(fd,&p,sizeof(p),eh.e_phoff+i*sizeof(p))!=sizeof(p))
            throw std::runtime_error("可执行加载段不完整");
        if (p.p_type!=PT_LOAD || !(p.p_flags&PF_X) || offset<p.p_offset ||
            offset-p.p_offset>=p.p_filesz) continue;
        if (pc || offset-p.p_offset>UINT64_MAX-p.p_vaddr)
            throw std::runtime_error("无法唯一确定该指令的链接地址");
        pc=p.p_vaddr+(offset-p.p_offset);
    }
    if (!pc) throw std::runtime_error("文件偏移不在可执行加载段");
    return *pc;
}

struct Register {int perf=-1;string name;};
Register gpr(uint64_t number) {
#if defined(__aarch64__)
    if (number<31) return {int(PERF_REG_ARM64_X0+number),"x"+to_string(number)};
    if (number==31) return {PERF_REG_ARM64_SP,"sp"};
#elif defined(__x86_64__)
    static const std::array<Register,16> regs{{
        {PERF_REG_X86_AX,"rax"},{PERF_REG_X86_DX,"rdx"},{PERF_REG_X86_CX,"rcx"},
        {PERF_REG_X86_BX,"rbx"},{PERF_REG_X86_SI,"rsi"},{PERF_REG_X86_DI,"rdi"},
        {PERF_REG_X86_BP,"rbp"},{PERF_REG_X86_SP,"rsp"},
        {PERF_REG_X86_R8,"r8"},{PERF_REG_X86_R9,"r9"},{PERF_REG_X86_R10,"r10"},
        {PERF_REG_X86_R11,"r11"},{PERF_REG_X86_R12,"r12"},{PERF_REG_X86_R13,"r13"},
        {PERF_REG_X86_R14,"r14"},{PERF_REG_X86_R15,"r15"}
    }};
    if (number<regs.size()) return regs[number];
#endif
    return {};
}

struct Base {
    Register reg;
    int64_t offset=0;
    explicit operator bool() const {return reg.perf>=0;}
};
Base baseOp(const Dwarf_Op &op) {
    if (op.atom>=DW_OP_breg0 && op.atom<=DW_OP_breg31)
        return {gpr(op.atom-DW_OP_breg0),int64_t(op.number)};
    if (op.atom==DW_OP_bregx) return {gpr(op.number),int64_t(op.number2)};
    return {};
}
Base cfaAt(const Api &a,Dwarf_CFI *cfi,uint64_t pc) {
    Dwarf_Frame *p=nullptr;
    if (!cfi || a.dwarf_cfi_addrframe(cfi,pc,&p)!=0 || !p) return {};
    std::unique_ptr<Dwarf_Frame,decltype(&std::free)> frame(p,&std::free);
    Dwarf_Op *ops=nullptr;
    size_t n=0;
    if (a.dwarf_frame_cfa(p,&ops,&n) || n!=1) return {};
    return baseOp(*ops);
}

// Only one unambiguous simple location is admissible. Never evaluate a DWARF
// expression by dereferencing live process memory after the event.
const Dwarf_Op *singleOp(const Api &a,Dwarf_Attribute *attr,uint64_t pc,string &why) {
    if (!attr) {why="无位置信息，可能已优化掉";return nullptr;}
    Dwarf_Op *ops[2]{};
    size_t count[2]{};
    const auto n=a.dwarf_getlocation_addr(attr,pc,ops,count,2);
    if (n!=1 || count[0]!=1) {
        if (!n) why="当前指令没有有效的位置区间";
        else if (n>1) why="同一指令有多个位置，无法唯一还原";
        else if (n<0) why="无法解码该位置描述";
        else why="复合、分片或计算表达式暂不可用";
        return nullptr;
    }
    return ops[0];
}

Base frameAt(const Api &a,Dwarf_Die *fn,uint64_t pc,const Base &cfa) {
    Dwarf_Attribute attr;
    string why;
    const auto op=singleOp(a,a.dwarf_attr(fn,DW_AT_frame_base,&attr),pc,why);
    if (!op) return {};
    if (op->atom==DW_OP_call_frame_cfa) return cfa;
    if (op->atom>=DW_OP_reg0 && op->atom<=DW_OP_reg31) return {gpr(op->atom-DW_OP_reg0),0};
    if (op->atom==DW_OP_regx) return {gpr(op->number),0};
    return baseOp(*op);
}

string label(const char *s) {
    if (!s) return {};
    return strnlen(s,241)>240?string():string(s);
}

void classify(const Api &a,Dwarf_Die *die,Field &f) {
    Dwarf_Attribute attr;
    Dwarf_Die declared,base;
    const auto ref=a.dwarf_attr_integrate(die,DW_AT_type,&attr);
    if (!ref || !a.dwarf_formref_die(ref,&declared) || a.dwarf_peel_type(&declared,&base)!=0) {
        f.reason="无法还原变量类型";
        return;
    }
    f.type=label(a.dwarf_diename(&base));
    const auto tag=a.dwarf_tag(&base);
    if (tag!=DW_TAG_base_type && tag!=DW_TAG_enumeration_type) {
        if (f.type.empty()) f.type=tag==DW_TAG_array_type?"array":
            tag==DW_TAG_pointer_type?"pointer":tag==DW_TAG_reference_type?"reference":"—";
        f.reason="仅支持整数、枚举、布尔和浮点标量";
        return;
    }
    if (tag==DW_TAG_enumeration_type) {
        Dwarf_Die underlying;
        const auto type=a.dwarf_attr_integrate(&base,DW_AT_type,&attr);
        if (type && a.dwarf_formref_die(type,&underlying)) base=underlying;
    }
    Dwarf_Word encoding=0;
    const int bytes=a.dwarf_bytesize(&base);
    const auto enc=a.dwarf_attr_integrate(&base,DW_AT_encoding,&attr);
    if (!enc || a.dwarf_formudata(enc,&encoding) ||
        (bytes!=1 && bytes!=2 && bytes!=4 && bytes!=8)) {
        f.reason="未知的编码或不支持的宽度";
        return;
    }
    f.bytes=unsigned(bytes);
    if (encoding==DW_ATE_signed || encoding==DW_ATE_signed_char) f.kind='i';
    else if (encoding==DW_ATE_unsigned || encoding==DW_ATE_unsigned_char) f.kind='u';
    else if (encoding==DW_ATE_boolean && bytes==1) f.kind='b';
    else if (encoding==DW_ATE_float && (bytes==4 || bytes==8)) f.kind='f';
    else {f.reason="不支持此数值类型";return;}
    if (f.type.empty()) f.type=string(1,f.kind)+to_string(8*f.bytes);
}

void locate(const Api &a,Dwarf_Die *die,uint64_t pc,const Base &frame,Field &f) {
    Dwarf_Attribute attr;
    if (a.dwarf_attr(die,DW_AT_start_scope,&attr)) {
        f.reason="无法确认该变量的生效范围";
        return;
    }
    auto *op=singleOp(a,a.dwarf_attr(die,DW_AT_location,&attr),pc,f.reason);
    if (!op) return;
    if ((op->atom>=DW_OP_reg0 && op->atom<=DW_OP_reg31) || op->atom==DW_OP_regx) {
        const Register reg=gpr(op->atom==DW_OP_regx?op->number:op->atom-DW_OP_reg0);
        if (reg.perf<0) {f.reason="该寄存器不在 Perf 通用寄存器集内";return;}
        f.reg=reg.perf;
        f.location=reg.name;
        return;
    }
    Base b;
    if (op->atom==DW_OP_fbreg) {
        if (!frame) {f.reason="缺少当前 PC 可用的帧基址或 CFA 规则";return;}
        b=frame;
        if (__builtin_add_overflow(b.offset,int64_t(op->number),&b.offset)) {
            f.reason="栈偏移超出范围";
            return;
        }
    } else {
        b=baseOp(*op);
        if (!b) {f.reason="该位置无法从本次寄存器与栈快照还原";return;}
    }
    // Limit address-valued locations to frame/stack bases. A frame pointer
    // may be above SP, so the final range check always uses the sampled SP.
    const bool sp=b.reg.name=="rsp" || b.reg.name=="sp";
    if (!sp && b.reg.name!="rbp" && b.reg.name!="x29") {
        f.reason="位置不是栈或帧基址相对地址";
        return;
    }
    f.location="["+b.reg.name+(b.offset<0?"":"+")+to_string(b.offset)+"]";
    if (sp && (b.offset<0 || b.offset>1024-int(f.bytes))) {
        f.reason="超出从 SP 开始的 1024 字节栈快照";
        return;
    }
    f.reg=b.reg.perf;
    f.offset=b.offset;
    f.stack=true;
}

// Linked images can omit .debug_aranges. Fall back to enumerating CUs
// without assuming the first compilation unit owns the selected PC.
int scopesFor(const Api &a,Dwarf *dw,uint64_t pc,Dwarf_Die &cu,Dwarf_Die **out) {
    if (a.dwarf_addrdie(dw,pc,&cu)) {
        const int count=a.dwarf_getscopes(&cu,pc,out);
        if (count>0) return count;
    }
    Dwarf_Off off=0,next=0;
    size_t size=0;
    for (int i=0;i<8192 && a.dwarf_nextcu(dw,off,&next,&size,nullptr,nullptr,nullptr)==0;++i) {
        if (next<=off || size>=next-off) break;
        if (a.dwarf_offdie(dw,off+size,&cu)) {
            const int count=a.dwarf_getscopes(&cu,pc,out);
            if (count>0) return count;
        }
        off=next;
    }
    return 0;
}

Catalogue resolveLocals(int fd,int symbols,uint64_t pc) {
    static const Api a;
    if (a.elf_version(EV_CURRENT)==EV_NONE) throw std::runtime_error("初始化 libelf 失败");
    std::unique_ptr<Dwarf,decltype(a.dwarf_end)> dw(a.dwarf_begin(symbols,DWARF_C_READ),a.dwarf_end);
    if (!dw) throw std::runtime_error("无法解析匹配的 DWARF 调试信息");
    Dwarf_Die cu{};
    Dwarf_Die *scopes=nullptr;
    const int count=scopesFor(a,dw.get(),pc,cu,&scopes);
    std::unique_ptr<Dwarf_Die,decltype(&std::free)> holder(scopes,&std::free);
    if (count<=0) return {{},"当前指令未找到匹配的调试作用域"};
    // .eh_frame lives in the executable even when DWARF is in a sidecar.
    std::unique_ptr<Elf,decltype(a.elf_end)> image(a.elf_begin(fd,ELF_C_READ,nullptr),a.elf_end);
    std::unique_ptr<Dwarf_CFI,decltype(a.dwarf_cfi_end)> eh(
        image?a.dwarf_getcfi_elf(image.get()):nullptr,a.dwarf_cfi_end);
    auto cfa=cfaAt(a,eh.get(),pc);
    if (!cfa) cfa=cfaAt(a,a.dwarf_getcfi(dw.get()),pc);
    Base frame;
    for (int i=0;i<count;++i) {
        if (a.dwarf_tag(scopes+i)==DW_TAG_subprogram) {
            frame=frameAt(a,scopes+i,pc,cfa);
            break;
        }
    }
    auto *line=a.dwarf_getsrc_die(&cu,pc);
    int row=0;
    const char *path=line?a.dwarf_linesrc(line,nullptr,nullptr):nullptr;
    if (line) a.dwarf_lineno(line,&row);
    Catalogue result;
    size_t seen=0;
    for (int i=0;i<count;++i) {
        const auto tag=a.dwarf_tag(scopes+i);
        if (tag!=DW_TAG_subprogram && tag!=DW_TAG_lexical_block &&
            tag!=DW_TAG_inlined_subroutine && tag!=DW_TAG_catch_block && tag!=DW_TAG_try_block)
            continue;
        Dwarf_Die child;
        if (a.dwarf_child(scopes+i,&child)!=0) continue;
        do {
            if (++seen>32768 || result.fields.size()>=256) {
                result.note="变量目录过大，已截断";
                return result;
            }
            const auto kind=a.dwarf_tag(&child);
            if (kind!=DW_TAG_formal_parameter && kind!=DW_TAG_variable) continue;
            Field f;
            f.name=label(a.dwarf_diename(&child));
            if (f.name.empty()) continue;
            classify(a,&child,f);
            int decl=0;
            if (kind==DW_TAG_variable && path && row>0 &&
                !a.dwarf_decl_line(&child,&decl) && decl>=row) {
                const char *file=a.dwarf_decl_file(&child);
                if (file && !std::strcmp(path,file)) f.reason="尚未越过声明行，请选择赋值后的指令";
            }
            if (std::any_of(result.fields.begin(),result.fields.end(),[&](const Field &v){return v.name==f.name;}))
                f.reason="被内层同名变量遮蔽";
            if (f.reason.empty()) locate(a,&child,pc,frame,f);
            result.fields.push_back(std::move(f));
        } while (!a.dwarf_siblingof(&child,&child));
        if (tag==DW_TAG_subprogram) break;
    }
    if (result.fields.empty()) result.note="此位置没有带名称的局部变量或参数";
    return result;
}
} // namespace

Catalogue inspect(int exeFd,uint64_t fileOffset) {
    try {
        const auto pc=linkPc(exeFd,fileOffset);
        const Fd symbols{watch::openPointSymbols(exeFd)};
        struct stat before{},after{};
        if (fstat(symbols.owned,&before)) throw std::runtime_error("调试文件不可用");
        auto result=resolveLocals(exeFd,symbols.owned,pc);
        if (fstat(symbols.owned,&after) || before.st_size!=after.st_size ||
            before.st_ctim.tv_sec!=after.st_ctim.tv_sec || before.st_ctim.tv_nsec!=after.st_ctim.tv_nsec)
            throw std::runtime_error("调试文件已经变化，请重新选点");
        return result;
    } catch (const std::runtime_error &e) {
        return {{},e.what()};
    }
}
} // namespace embwave::point
#else
namespace embwave::point {
Catalogue inspect(int,uint64_t) {
    return {{},"采集器构建时缺少 libdw 开发头文件，当前仅支持命中事件。"};
}
} // namespace embwave::point
#endif
