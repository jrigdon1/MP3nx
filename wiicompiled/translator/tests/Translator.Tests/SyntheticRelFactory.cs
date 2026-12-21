using System.Buffers.Binary;

namespace Translator.Tests;

/// <summary>Writes small REL modules: section 1 is code, section 2 data, section 3 BSS.</summary>
internal static class SyntheticRelFactory
{
    public const byte Text = 1;
    public const byte Data = 2;
    public const byte Bss = 3;

    /// <summary>Patch <paramref name="Offset"/> of <paramref name="Section"/> with an address in another module (0 is the DOL).</summary>
    internal readonly record struct Relocation(uint Module, byte Section, uint Offset, byte Type, byte TargetSection, uint Addend);

    public static byte[] CreateBytes(
        uint moduleId, uint[] text, uint[] data, uint bssSize = 0, uint version = 3, uint align = 0x20, params Relocation[] relocations)
    {
        var sectionTable = version == 1 ? 0x40u : 0x4Cu;
        var textOffset = sectionTable + (4 * 8);
        textOffset = (textOffset + 0x1Fu) & ~0x1Fu;
        var dataOffset = textOffset + (uint)(text.Length * 4);
        var importTable = dataOffset + (uint)(data.Length * 4);
        var imports = relocations.GroupBy(static r => r.Module).ToArray();
        var cursor = importTable + (uint)(imports.Length * 8);

        var words = new List<(uint Offset, uint Value)>
        {
            (0x00, moduleId), (0x0C, 4), (0x10, sectionTable), (0x1C, version), (0x20, bssSize),
            (0x28, importTable), (0x2C, (uint)(imports.Length * 8)),
            (0x30, ((uint)Text << 24) | Bss), // prolog at the start of the code; no epilog or unresolved
            (sectionTable + 8, textOffset | 1u), (sectionTable + 12, (uint)(text.Length * 4)),
            (sectionTable + 16, dataOffset), (sectionTable + 20, (uint)(data.Length * 4)),
            (sectionTable + 28, bssSize)
        };
        if (version > 1)
        {
            words.Add((0x40, align));
            words.Add((0x44, 0x20));
        }
        words.AddRange(text.Select((value, i) => (textOffset + (uint)(i * 4), value)));
        words.AddRange(data.Select((value, i) => (dataOffset + (uint)(i * 4), value)));

        for (var i = 0; i < imports.Length; i++)
        {
            words.Add((importTable + (uint)(i * 8), imports[i].Key));
            words.Add((importTable + (uint)(i * 8) + 4, cursor));
            foreach (var section in imports[i].GroupBy(static r => r.Section))
            {
                Entry(0, 202, section.Key, 0);
                var previous = 0u;
                foreach (var relocation in section.OrderBy(static r => r.Offset))
                {
                    Entry(relocation.Offset - previous, relocation.Type, relocation.TargetSection, relocation.Addend);
                    previous = relocation.Offset;
                }
            }
            Entry(0, 203, 0, 0);
        }

        var image = new byte[cursor];
        foreach (var (offset, value) in words)
        {
            BinaryPrimitives.WriteUInt32BigEndian(image.AsSpan((int)offset, 4), value);
        }
        return image;

        void Entry(uint delta, byte type, byte section, uint addend)
        {
            words.Add((cursor, (delta << 16) | ((uint)type << 8) | section));
            words.Add((cursor + 4, addend));
            cursor += 8;
        }
    }
}
