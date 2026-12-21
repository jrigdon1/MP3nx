using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.IO;
using System.Linq;
using Translator.Core.IO;
using Translator.Core.Loading;

namespace Translator.Core.Parsing.Rel;

public sealed partial class RelFile
{
    private readonly byte[] _raw;
    // Where the import table's relocation streams live: the REL itself, or a stream converted from an RSO.
    private readonly byte[] _relocationData;

    /// <summary>A function the header names by section and offset.</summary>
    public readonly record struct HeaderFunction(byte Section, uint Offset);

    private RelFile(byte[] raw,
        IReadOnlyList<RelSection> sections,
        IReadOnlyList<RelImportEntry> imports,
        uint totalSize,
        uint moduleId,
        uint alignment,
        HeaderFunction? prolog,
        HeaderFunction? epilog,
        HeaderFunction? unresolved,
        byte[]? relocationData = null)
    {
        _raw = raw;
        _relocationData = relocationData ?? raw;
        Sections = sections;
        _imports = imports;
        _totalSize = totalSize;
        ModuleId = moduleId;
        Alignment = alignment;
        Prolog = prolog;
        Epilog = epilog;
        Unresolved = unresolved;
    }

    private readonly IReadOnlyList<RelImportEntry> _imports;
    private readonly uint _totalSize;

    public uint FileSize => (uint)_raw.Length;
    /// <summary>Bytes the module occupies in guest memory, BSS included.</summary>
    public uint ImageSize => _totalSize;
    public uint ModuleId { get; }
    public uint Alignment { get; }
    public HeaderFunction? Prolog { get; }
    public HeaderFunction? Epilog { get; }
    public HeaderFunction? Unresolved { get; }
    public IReadOnlyList<RelSection> Sections { get; }

    public static RelFile Load(string path)
    {
        var raw = TrackedFs.ReadAllBytes(path);
        using var stream = new MemoryStream(raw, writable: false);
        using var reader = new BigEndianBinaryReader(stream, leaveOpen: true);

        var moduleId = reader.ReadUInt32();

        reader.Seek(0x0C, SeekOrigin.Begin);
        var sectionCount = reader.ReadUInt32();
        var sectionTableOffset = reader.ReadUInt32();

        reader.Seek(0x1C, SeekOrigin.Begin);
        var version = reader.ReadUInt32();
        var bssSize = reader.ReadUInt32();

        reader.Seek(0x28, SeekOrigin.Begin);
        var importTableOffset = reader.ReadUInt32();
        var importTableSize = reader.ReadUInt32();

        var prologSection = reader.ReadByte(); // 0x30
        var epilogSection = reader.ReadByte(); // 0x31
        var unresolvedSection = reader.ReadByte(); // 0x32
        var bssSectionIndex = reader.ReadByte(); // 0x33

        var prologOffset = reader.ReadUInt32(); // within prolog section (0x34)
        var epilogOffset = reader.ReadUInt32(); // within epilog section (0x38)
        var unresolvedOffset = reader.ReadUInt32(); // within unresolved section (0x3C)

        // Version 1 headers end at 0x40; the alignment fields arrived with version 2.
        var align = version == 1 ? 0u : reader.ReadUInt32(); // 0x40
        var bssAlign = version == 1 ? 0u : reader.ReadUInt32(); // 0x44

        // Basic validation
        if (sectionTableOffset + sectionCount * 8 > raw.Length)
        {
            throw new InvalidDataException("Section table extends beyond REL bounds");
        }

        if (importTableOffset + importTableSize > raw.Length)
        {
            throw new InvalidDataException("Import table extends beyond REL bounds");
        }

        var sections = ParseSections(raw, sectionTableOffset, sectionCount);
        if (bssAlign == 0)
        {
            bssAlign = 0x20;
        }
        var bssOffset = AlignUp(CalculateBssOffset(raw.Length), bssAlign);
        var totalSize = checked(bssOffset + bssSize);
        var adjustedSections = ApplyBssLayout(sections, bssSectionIndex, bssOffset, bssSize);
        var imports = ParseImports(raw, importTableOffset, importTableSize);

        return new RelFile(
            raw,
            new ReadOnlyCollection<RelSection>(adjustedSections),
            new ReadOnlyCollection<RelImportEntry>(imports),
            totalSize,
            moduleId,
            align,
            Function(prologSection, prologOffset, "prolog"),
            Function(epilogSection, epilogOffset, "epilog"),
            Function(unresolvedSection, unresolvedOffset, "unresolved"));

        // Section 0 is always the null section, so it marks an absent function.
        HeaderFunction? Function(byte section, uint offset, string label)
        {
            if (section == 0)
            {
                return null;
            }
            if (section >= adjustedSections.Count || !adjustedSections[section].Executable || offset >= adjustedSections[section].Size)
            {
                throw new InvalidDataException($"REL {label} function (section {section}, offset 0x{offset:X}) is not in an executable section.");
            }
            return new HeaderFunction(section, offset);
        }
    }

    private static List<RelSection> ParseSections(byte[] raw, uint offset, uint count)
    {
        var sections = new List<RelSection>((int)count);
        for (var i = 0; i < count; i++)
        {
            var entryOffset = checked((int)(offset + (uint)(i * 8)));
            var offRaw = ReadUInt32(raw, entryOffset);
            var size = ReadUInt32(raw, entryOffset + 4);
            var executable = (offRaw & 1) != 0;
            var fileOffset = offRaw & ~1u;
            sections.Add(new RelSection(i, fileOffset, size, executable));
        }
        return sections;
    }

    private static List<RelSection> ApplyBssLayout(List<RelSection> sections, byte bssSectionIndex, uint bssOffset, uint bssSize)
    {
        // REL BSS sections have fileOffset==0; the runtime loader fills the real address in at load
        // time. We place BSS right after the loaded REL bytes in our flat image so relocations that
        // target or write into BSS resolve in-bounds.
        var bssCursor = bssOffset;
        var bssEnd = checked(bssOffset + bssSize);

        var adjusted = new List<RelSection>(sections.Count);
        foreach (var section in sections)
        {
            var isBss = section.FileOffset == 0 && (section.Size != 0 || section.Index == bssSectionIndex);
            if (!isBss)
            {
                adjusted.Add(section);
                continue;
            }

            if (bssCursor > bssEnd)
            {
                throw new InvalidDataException("BSS layout exceeded declared BSS size");
            }

            adjusted.Add(new RelSection(section.Index, bssCursor, section.Size, section.Executable));
            bssCursor = checked(bssCursor + section.Size);
        }

        if (bssCursor > bssEnd)
        {
            throw new InvalidDataException($"BSS section sizes exceed header bssSize (cursor=0x{bssCursor:X8}, end=0x{bssEnd:X8})");
        }

        return adjusted;
    }

    private static List<RelImportEntry> ParseImports(byte[] raw, uint offset, uint size)
    {
        var imports = new List<RelImportEntry>((int)(size / 8));
        for (var cursor = offset; cursor < offset + size; cursor += 8)
        {
            var moduleId = ReadUInt32(raw, (int)cursor);
            var relocationOffset = ReadUInt32(raw, (int)cursor + 4);
            imports.Add(new RelImportEntry(moduleId, relocationOffset));
        }
        return imports;
    }

    private static uint CalculateBssOffset(int fileSize)
    {
        // BSS placement must be deterministic for offline relocation. We assume the common
        // OSAllocFromHeap layout, alignUp(size + 0x20 header, 0x20) = (size + 0x20 + 0x1F) & ~0x1F,
        // and place BSS right after the heap-rounded REL allocation; a future REL consumer with a
        // different allocator would need its own placement policy.
        const uint heapAlign = 0x20;
        const uint heapHeaderSize = 0x20;
        return AlignUp(checked((uint)fileSize + heapHeaderSize), heapAlign);
    }

    private static uint AlignUp(uint value, uint alignment)
    {
        if (alignment == 0)
        {
            return value;
        }

        if ((alignment & (alignment - 1)) != 0)
        {
            throw new InvalidDataException($"Alignment must be a power of two (got 0x{alignment:X})");
        }

        var mask = alignment - 1;
        return checked((value + mask) & ~mask);
    }

    public RelImage BuildImage(uint baseAddress,
        uint dolBaseAddress = MemoryLayout.DolBaseAddress,
        bool applyRelocations = true)
    {
        var buffer = new byte[checked((int)_totalSize)];
        Buffer.BlockCopy(_raw, 0, buffer, 0, _raw.Length);

        if (applyRelocations)
        {
            // With a single REL every import other than the DOL's is the module itself.
            ApplyRelocations(buffer, baseAddress, dolBaseAddress, (_, symbolSection) =>
            {
                if (symbolSection >= Sections.Count)
                {
                    throw new InvalidDataException($"Relocation referenced unknown symbol section {symbolSection}");
                }
                return baseAddress + Sections[symbolSection].FileOffset;
            });
        }

        return new RelImage(buffer, baseAddress);
    }

    /// <summary>
    /// Builds the image of one module among several. <paramref name="sectionAddress"/> maps an imported
    /// module ID and section index to its guest address; the DOL (module 0) never reaches it.
    /// </summary>
    public RelImage BuildLinkedImage(uint baseAddress, Func<uint, byte, uint> sectionAddress)
    {
        var buffer = new byte[checked((int)_totalSize)];
        Buffer.BlockCopy(_raw, 0, buffer, 0, _raw.Length);
        ApplyRelocations(buffer, baseAddress, MemoryLayout.DolBaseAddress, sectionAddress);
        return new RelImage(buffer, baseAddress);
    }

    private void ApplyRelocations(byte[] memory, uint baseAddress, uint dolBaseAddress, Func<uint, byte, uint> sectionAddress)
    {
        foreach (var import in _imports)
        {
            uint currentOffset = 0;
            byte currentSection = 0;
            var cursor = import.RelocationOffset;

            while (true)
            {
                var delta = ReadUInt16(_relocationData, (int)cursor);
                var type = (RelocationType)_relocationData[cursor + 2];
                var symbolSection = _relocationData[cursor + 3];
                var addend = ReadUInt32(_relocationData, (int)cursor + 4);
                cursor += 8;

                if (type == RelocationType.R_RVL_STOP)
                {
                    break;
                }

                if (type == RelocationType.R_RVL_SECT)
                {
                    currentSection = symbolSection;
                    currentOffset = 0;
                    continue;
                }

                currentOffset = checked(currentOffset + delta);
                if (currentSection >= Sections.Count)
                {
                    throw new InvalidDataException($"Relocation referenced unknown section index {currentSection}");
                }

                var dstSection = Sections[currentSection];
                var dst = baseAddress + dstSection.FileOffset + currentOffset;

                uint target;
                if (import.ModuleId == 0)
                {
                    target = addend;
                    if (target < MemoryLayout.RamBase)
                    {
                        target = dolBaseAddress + target;
                    }
                }
                else
                {
                    target = unchecked(sectionAddress(import.ModuleId, symbolSection) + addend);
                }

                var memIndex = checked((int)(dst - baseAddress));

                switch (type)
                {
                    // Every type OSLink itself handles; any other encoding reaches
                    // the default arm and fails loudly.
                    case RelocationType.R_PPC_NONE:
                    case RelocationType.R_RVL_NONE:
                        break;
                    case RelocationType.R_PPC_ADDR32:
                        WriteUInt32(memory, memIndex, target);
                        break;
                    case RelocationType.R_PPC_ADDR24:
                        WriteUInt32(memory, memIndex, (ReadUInt32(memory, memIndex) & 0xFC000003) | (target & 0x03FFFFFC));
                        break;
                    case RelocationType.R_PPC_ADDR16:
                    case RelocationType.R_PPC_ADDR16_LO:
                        WriteUInt16(memory, memIndex, (ushort)(target & 0xFFFF));
                        break;
                    case RelocationType.R_PPC_ADDR16_HI:
                        WriteUInt16(memory, memIndex, (ushort)(target >> 16));
                        break;
                    case RelocationType.R_PPC_ADDR16_HA:
                        WriteUInt16(memory, memIndex, (ushort)(((target + 0x8000) >> 16) & 0xFFFF));
                        break;
                    case RelocationType.R_PPC_REL24:
                        {
                            var disp = BranchDisplacement(target, dst, 0x02000000);
                            WriteUInt32(memory, memIndex, (ReadUInt32(memory, memIndex) & 0xFC000003) | (disp & 0x03FFFFFC));
                            break;
                        }
                    case RelocationType.R_PPC_REL14:
                    case RelocationType.R_PPC_REL14_BRTAKEN:
                    case RelocationType.R_PPC_REL14_BRNTAKEN:
                        {
                            var disp = BranchDisplacement(target, dst, 0x8000);
                            WriteUInt32(memory, memIndex, (ReadUInt32(memory, memIndex) & 0xFFFF0003) | (disp & 0xFFFC));
                            break;
                        }
                    default:
                        throw new NotSupportedException($"Unhandled relocation type {type} at 0x{dst:X8}");
                }
            }
        }
    }

    // A branch that cannot reach would otherwise be truncated into a call to unrelated code.
    private static uint BranchDisplacement(uint target, uint source, int reach)
    {
        var displacement = unchecked((int)(target - source));
        if (displacement < -reach || displacement >= reach)
        {
            throw new InvalidDataException($"Branch at 0x{source:X8} cannot reach 0x{target:X8}; the modules are placed too far apart.");
        }
        return unchecked((uint)displacement);
    }

    private static ushort ReadUInt16(IReadOnlyList<byte> data, int offset)
    {
        if (offset + 2 > data.Count)
        {
            throw new InvalidDataException("Attempted to read past end of REL payload");
        }
        Span<byte> buffer = stackalloc byte[2];
        buffer[0] = data[offset];
        buffer[1] = data[offset + 1];
        return BinaryPrimitives.ReadUInt16BigEndian(buffer);
    }

    private static uint ReadUInt32(IReadOnlyList<byte> data, int offset)
    {
        if (offset + 4 > data.Count)
        {
            throw new InvalidDataException("Attempted to read past end of REL payload");
        }
        Span<byte> buffer = stackalloc byte[4];
        buffer[0] = data[offset];
        buffer[1] = data[offset + 1];
        buffer[2] = data[offset + 2];
        buffer[3] = data[offset + 3];
        return BinaryPrimitives.ReadUInt32BigEndian(buffer);
    }

    private static void WriteUInt16(IList<byte> data, int offset, ushort value)
    {
        if (offset < 0 || offset + 2 > data.Count)
        {
            throw new InvalidDataException("Attempted to write past end of REL memory");
        }
        Span<byte> buffer = stackalloc byte[2];
        BinaryPrimitives.WriteUInt16BigEndian(buffer, value);
        data[offset] = buffer[0];
        data[offset + 1] = buffer[1];
    }

    private static void WriteUInt32(IList<byte> data, int offset, uint value)
    {
        if (offset < 0 || offset + 4 > data.Count)
        {
            throw new InvalidDataException("Attempted to write past end of REL memory");
        }
        Span<byte> buffer = stackalloc byte[4];
        BinaryPrimitives.WriteUInt32BigEndian(buffer, value);
        data[offset] = buffer[0];
        data[offset + 1] = buffer[1];
        data[offset + 2] = buffer[2];
        data[offset + 3] = buffer[3];
    }
}
