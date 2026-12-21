using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.IO;
using System.Linq;
using System.Text;
using Translator.Core.IO;
using Translator.Core.Loading;

namespace Translator.Core.Parsing.Rel;

/// <summary>
/// RSO modules (the Revolution SDK's symbol-linked relocatable objects, used by Metroid Prime 3 among
/// others). An RSO is read into the same <see cref="RelFile"/> model as a REL: its sections stay at their
/// file offsets, its internal relocations become relocations against its own module ID and its imports,
/// resolved by name against the static module's exports (a .sel file), become relocations against the
/// DOL. Only the resident part is kept, as the SDK keeps it after linking: everything before the internal
/// relocation table (RSOGetFixedSize(rso, 1)), with BSS following at the next 32-byte boundary.
/// </summary>
public sealed partial class RelFile
{
    private const int RsoHeaderSize = 0x58;
    private const uint RsoAlignment = 0x20;

    /// <summary>Loads an RSO, resolving its imports through <paramref name="staticSymbols"/>.</summary>
    public static RelFile LoadRso(string path, uint moduleId, RsoStaticSymbols staticSymbols) =>
        FromRso(TrackedFs.ReadAllBytes(path), moduleId, staticSymbols, Path.GetFileName(path));

    public static RelFile FromRso(byte[] rso, uint moduleId, RsoStaticSymbols staticSymbols, string name = "RSO")
    {
        if (moduleId == 0)
        {
            throw new InvalidDataException($"RSO '{name}' needs a module ID other than 0, which is reserved for the DOL.");
        }
        if (rso.Length < RsoHeaderSize)
        {
            throw new InvalidDataException($"RSO '{name}' is shorter than its header.");
        }

        uint U32(int offset) => BinaryPrimitives.ReadUInt32BigEndian(rso.AsSpan(offset, 4));
        var sectionCount = U32(0x08);
        var sectionTableOffset = U32(0x0C);
        var bssSize = U32(0x1C);
        var prologSection = rso[0x20];
        var epilogSection = rso[0x21];
        var unresolvedSection = rso[0x22];
        var bssSectionIndex = rso[0x23];
        var prologOffset = U32(0x24);
        var epilogOffset = U32(0x28);
        var unresolvedOffset = U32(0x2C);
        var internalRelOffset = U32(0x30);
        var internalRelSize = U32(0x34);
        var externalRelOffset = U32(0x38);
        var externalRelSize = U32(0x3C);
        var importTableOffset = U32(0x4C);
        var importTableSize = U32(0x50);
        var importNameOffset = U32(0x54);

        if (sectionCount > 0xFF || (ulong)sectionTableOffset + sectionCount * 8 > (ulong)rso.Length)
        {
            throw new InvalidDataException($"RSO '{name}' section table is out of bounds.");
        }
        Within(internalRelOffset, internalRelSize, "internal relocation table");
        Within(externalRelOffset, externalRelSize, "external relocation table");
        Within(importTableOffset, importTableSize, "import table");

        // The resident part ends where the internal relocations begin; the SDK frees the rest.
        var residentSize = internalRelOffset;
        if (residentSize < RsoHeaderSize)
        {
            throw new InvalidDataException($"RSO '{name}' has no internal relocation table offset, so its resident size is unknown.");
        }

        // RSO section tables carry no executable flag: the sections the header's functions live in are the code.
        var codeSections = new HashSet<int> { prologSection, epilogSection, unresolvedSection };
        codeSections.Remove(0);
        var sections = new List<RelSection>((int)sectionCount);
        for (var i = 0; i < sectionCount; i++)
        {
            var offset = U32((int)sectionTableOffset + i * 8) & ~1u;
            var size = U32((int)sectionTableOffset + i * 8 + 4);
            if (offset != 0 && (ulong)offset + size > residentSize)
            {
                throw new InvalidDataException(
                    $"RSO '{name}' section {i} (0x{offset:X}+0x{size:X}) lies outside the resident part (0x{residentSize:X} bytes).");
            }
            sections.Add(new RelSection(i, offset, size, codeSections.Contains(i) && offset != 0));
        }

        var bssOffset = AlignUp(residentSize, RsoAlignment);
        var adjustedSections = ApplyBssLayout(sections, bssSectionIndex, bssOffset, bssSize);

        var imports = new List<(string Name, uint Address)>();
        for (var cursor = importTableOffset; cursor < importTableOffset + importTableSize; cursor += 12)
        {
            var symbolName = ReadCString(rso, checked(importNameOffset + U32((int)cursor)), name);
            if (!staticSymbols.TryResolve(symbolName, out var address, out var problem))
            {
                throw new InvalidDataException($"RSO '{name}' imports '{symbolName}': {problem}");
            }
            imports.Add((symbolName, address));
        }

        var internalEntries = ReadRsoRelocations(rso, internalRelOffset, internalRelSize).Select(entry =>
        {
            if (entry.Index >= sectionCount)
            {
                throw new InvalidDataException($"RSO '{name}' relocates against section {entry.Index}, but has {sectionCount}.");
            }
            return (entry.Offset, entry.Type, Section: (byte)entry.Index, entry.Addend);
        }).ToList();
        var externalEntries = ReadRsoRelocations(rso, externalRelOffset, externalRelSize).Select(entry =>
        {
            if (entry.Index >= imports.Count)
            {
                throw new InvalidDataException($"RSO '{name}' relocates against import {entry.Index}, but has {imports.Count}.");
            }
            var target = unchecked(imports[(int)entry.Index].Address + entry.Addend);
            if (target < MemoryLayout.RamBase)
            {
                throw new InvalidDataException(
                    $"RSO '{name}' import '{imports[(int)entry.Index].Name}' resolves to 0x{target:X8}, below guest RAM.");
            }
            return (entry.Offset, entry.Type, Section: (byte)0, Addend: target);
        }).ToList();

        // Re-encode both lists as REL relocation streams: one import entry for the module itself, one for the DOL.
        using var stream = new MemoryStream();
        var relImports = new List<RelImportEntry>();
        foreach (var (targetModule, entries) in new[] { (moduleId, internalEntries), (0u, externalEntries) })
        {
            if (entries.Count == 0)
            {
                continue;
            }
            relImports.Add(new RelImportEntry(targetModule, (uint)stream.Position));
            WriteRelStream(stream, entries, adjustedSections, residentSize, name);
        }

        var image = rso.AsSpan(0, (int)residentSize).ToArray();
        var totalSize = checked(bssOffset + bssSize);
        return new RelFile(
            image,
            new ReadOnlyCollection<RelSection>(adjustedSections),
            new ReadOnlyCollection<RelImportEntry>(relImports),
            totalSize,
            moduleId,
            RsoAlignment,
            Function(prologSection, prologOffset, "prolog"),
            Function(epilogSection, epilogOffset, "epilog"),
            Function(unresolvedSection, unresolvedOffset, "unresolved"),
            stream.ToArray());

        void Within(uint offset, uint size, string what)
        {
            if ((ulong)offset + size > (ulong)rso.Length)
            {
                throw new InvalidDataException($"RSO '{name}' {what} extends beyond the file.");
            }
        }

        HeaderFunction? Function(byte section, uint offset, string label)
        {
            if (section == 0)
            {
                return null;
            }
            if (section >= adjustedSections.Count || !adjustedSections[section].Executable || offset >= adjustedSections[section].Size)
            {
                throw new InvalidDataException($"RSO '{name}' {label} function (section {section}, offset 0x{offset:X}) is not in a code section.");
            }
            return new HeaderFunction(section, offset);
        }
    }

    private readonly record struct RsoRelocation(uint Offset, uint Index, RelocationType Type, uint Addend);

    private static IEnumerable<RsoRelocation> ReadRsoRelocations(byte[] rso, uint offset, uint size)
    {
        for (var cursor = offset; cursor + 12 <= offset + size; cursor += 12)
        {
            var info = BinaryPrimitives.ReadUInt32BigEndian(rso.AsSpan((int)cursor + 4, 4));
            yield return new RsoRelocation(
                BinaryPrimitives.ReadUInt32BigEndian(rso.AsSpan((int)cursor, 4)),
                info >> 8,
                (RelocationType)(info & 0xFF),
                BinaryPrimitives.ReadUInt32BigEndian(rso.AsSpan((int)cursor + 8, 4)));
        }
    }

    // RSO relocations name their target by offset into the file; REL streams by section and a running
    // delta, so sort, switch section with R_RVL_SECT and bridge gaps over 0xFFFF with R_RVL_NONE.
    private static void WriteRelStream(
        MemoryStream stream,
        List<(uint Offset, RelocationType Type, byte Section, uint Addend)> entries,
        IReadOnlyList<RelSection> sections,
        uint residentSize,
        string name)
    {
        var currentSection = -1;
        uint cursor = 0;
        foreach (var entry in entries.OrderBy(static e => e.Offset))
        {
            var section = sections.FirstOrDefault(s =>
                s.FileOffset != 0 && s.FileOffset < residentSize && entry.Offset >= s.FileOffset && entry.Offset - s.FileOffset < s.Size);
            if (section is null)
            {
                throw new InvalidDataException($"RSO '{name}' relocates offset 0x{entry.Offset:X}, which is in no loaded section.");
            }
            if (section.Index != currentSection)
            {
                WriteEntry(0, RelocationType.R_RVL_SECT, (byte)section.Index, 0);
                currentSection = section.Index;
                cursor = 0;
            }
            var delta = entry.Offset - section.FileOffset - cursor;
            while (delta > 0xFFFF)
            {
                WriteEntry(0xFFFF, RelocationType.R_RVL_NONE, 0, 0);
                delta -= 0xFFFF;
            }
            WriteEntry((ushort)delta, entry.Type, entry.Section, entry.Addend);
            cursor = entry.Offset - section.FileOffset;
        }
        WriteEntry(0, RelocationType.R_RVL_STOP, 0, 0);

        void WriteEntry(ushort delta, RelocationType type, byte section, uint addend)
        {
            Span<byte> entry = stackalloc byte[8];
            BinaryPrimitives.WriteUInt16BigEndian(entry, delta);
            entry[2] = (byte)type;
            entry[3] = section;
            BinaryPrimitives.WriteUInt32BigEndian(entry[4..], addend);
            stream.Write(entry);
        }
    }

    internal static string ReadCString(byte[] data, uint offset, string name)
    {
        if (offset >= data.Length)
        {
            throw new InvalidDataException($"'{name}' names a symbol outside the file.");
        }
        var end = Array.IndexOf(data, (byte)0, (int)offset);
        if (end < 0)
        {
            throw new InvalidDataException($"'{name}' has an unterminated symbol name.");
        }
        return Encoding.Latin1.GetString(data, (int)offset, end - (int)offset);
    }
}

/// <summary>
/// The static module's exports (an RSO-format .sel file): names with section-relative values. The .sel's
/// own section table is empty, so the DOL address of each section index comes from the manifest.
/// </summary>
public sealed class RsoStaticSymbols
{
    /// <summary>ELF SHN_ABS: the value is an absolute address.</summary>
    public const uint AbsoluteSection = 0xFFF1;

    private readonly Dictionary<string, (uint Section, uint Value)> _exports;
    private readonly IReadOnlyDictionary<uint, uint> _sectionAddresses;

    private RsoStaticSymbols(Dictionary<string, (uint, uint)> exports, IReadOnlyDictionary<uint, uint> sectionAddresses)
    {
        _exports = exports;
        _sectionAddresses = sectionAddresses;
    }

    public int Count => _exports.Count;

    public static RsoStaticSymbols Load(string path, IReadOnlyDictionary<uint, uint> sectionAddresses) =>
        FromSel(TrackedFs.ReadAllBytes(path), sectionAddresses, Path.GetFileName(path));

    public static RsoStaticSymbols FromSel(byte[] sel, IReadOnlyDictionary<uint, uint> sectionAddresses, string name = "selfile")
    {
        if (sel.Length < 0x58)
        {
            throw new InvalidDataException($"'{name}' is shorter than an RSO header.");
        }
        uint U32(int offset) => BinaryPrimitives.ReadUInt32BigEndian(sel.AsSpan(offset, 4));
        var exportOffset = U32(0x40);
        var exportSize = U32(0x44);
        var exportNames = U32(0x48);
        if ((ulong)exportOffset + exportSize > (ulong)sel.Length)
        {
            throw new InvalidDataException($"'{name}' export table extends beyond the file.");
        }
        var exports = new Dictionary<string, (uint, uint)>(StringComparer.Ordinal);
        for (var cursor = exportOffset; cursor + 16 <= exportOffset + exportSize; cursor += 16)
        {
            var symbol = RelFile.ReadCString(sel, checked(exportNames + U32((int)cursor)), name);
            var value = U32((int)cursor + 4);
            var section = U32((int)cursor + 8);
            if (!exports.TryAdd(symbol, (section, value)))
            {
                throw new InvalidDataException($"'{name}' exports '{symbol}' twice.");
            }
        }
        return new RsoStaticSymbols(exports, sectionAddresses);
    }

    public bool TryResolve(string symbol, out uint address, out string problem)
    {
        address = 0;
        if (!_exports.TryGetValue(symbol, out var export))
        {
            problem = "the static module does not export it";
            return false;
        }
        if (export.Section == AbsoluteSection)
        {
            address = export.Value;
            problem = string.Empty;
            return true;
        }
        if (!_sectionAddresses.TryGetValue(export.Section, out var sectionAddress))
        {
            problem = $"it is in static section {export.Section}, which inputs.rso_static.section_addresses does not place";
            return false;
        }
        address = unchecked(sectionAddress + export.Value);
        problem = string.Empty;
        return true;
    }
}
