#include "dm.hpp"
#include <mach-o/loader.h>
#include <cstring>

namespace arm64 {

MachO macho;

bool load(uptr image) {
    auto header = memory::read<mach_header_64>(image);

    if (header.magic != MH_MAGIC_64 || header.cputype != CPU_TYPE_ARM64)
        return false;
    if (!header.sizeofcmds || header.sizeofcmds > 0x100000)
        return false;

    std::vector<uint8_t> cmds(header.sizeofcmds);
    if (!memory::read(image + sizeof(header), cmds.data(), cmds.size()))
        return false;

    macho = {};
    memory::segments.clear();

    uptr preferred = 0;
    uptr text = 0;
    size_t textSize = 0;
    uint64_t funcDataoff = 0;
    uint64_t funcDatasize = 0;
    struct FileSeg {
        uint64_t fileoff;
        uint64_t filesize;
        uint64_t vmaddr;
    };
    std::vector<FileSeg> fileSegs;

    for (size_t at = 0, n = 0; n < header.ncmds; ++n) {
        if (at + sizeof(load_command) > cmds.size())
            return false;

        load_command cmd;
        std::memcpy(&cmd, cmds.data() + at, sizeof(cmd));

        if (cmd.cmdsize < sizeof(cmd) || cmd.cmdsize > cmds.size() - at)
            return false;

        if (cmd.cmd == LC_FUNCTION_STARTS && cmd.cmdsize >= sizeof(linkedit_data_command)) {
            linkedit_data_command data;
            std::memcpy(&data, cmds.data() + at, sizeof(data));
            funcDataoff = data.dataoff;
            funcDatasize = data.datasize;
        }

        if (cmd.cmd == LC_SEGMENT_64 && cmd.cmdsize >= sizeof(segment_command_64)) {
            segment_command_64 seg;
            std::memcpy(&seg, cmds.data() + at, sizeof(seg));

            if (seg.nsects > (cmd.cmdsize - sizeof(seg)) / sizeof(section_64))
                return false;

            std::string segment(seg.segname, strnlen(seg.segname, 16));
            fileSegs.push_back({seg.fileoff, seg.filesize, seg.vmaddr});

            if (segment == "__TEXT") {
                preferred = seg.vmaddr;

                for (uint32_t i = 0; i < seg.nsects; ++i) {
                    section_64 sec;
                    std::memcpy(&sec, cmds.data() + at + sizeof(seg) + i * sizeof(sec), sizeof(sec));
                    std::string name(sec.sectname, strnlen(sec.sectname, 16));

                    if (name != "__text")
                        continue;
                    if (text || sec.addr < seg.vmaddr || sec.size > seg.vmsize || sec.addr - seg.vmaddr > seg.vmsize - sec.size)
                        return false;

                    text = sec.addr;
                    textSize = sec.size;
                }
            }

            if ((seg.initprot & VM_PROT_READ) && seg.vmsize)
                memory::segments.push_back({seg.vmaddr, static_cast<size_t>(seg.vmsize), segment});
        }

        at += cmd.cmdsize;
    }

    if (!preferred)
        return false;

    if (text && textSize) {
        macho.textStart = text - preferred;
        macho.textEnd = macho.textStart + textSize;
        macho.valid = true;
    }

    // LC_FUNCTION_STARTS holds a file offset in __LINKEDIT; translate it to an
    // RVA through the segment that contains it (fileoff and vmaddr differ for
    // segments after __DATA's zero-filled pages).
    if (funcDataoff && funcDatasize) {
        for (const auto& seg : fileSegs) {
            if (funcDataoff >= seg.fileoff && funcDataoff < seg.fileoff + seg.filesize) {
                macho.funcStarts = (uptr)(seg.vmaddr - preferred) + (uptr)(funcDataoff - seg.fileoff);
                macho.funcStartsSize = (size_t)funcDatasize;
                break;
            }
        }
    }

    for (auto& seg : memory::segments)
        seg.start += image - preferred;

    return true;
}

}
