using System.Buffers.Binary;
using System.Text;
using Translator.Cli.Configuration;
using Translator.Core.Loading;
using Translator.Core.Parsing.Rel;

namespace Translator.Tests;

/// <summary>RSO modules and their .sel static exports, built here byte by byte.</summary>
public sealed class RsoModuleTests
{
    private const uint Entry = 0x80004000;
    private const uint Base = 0x80010000;
    private const uint Blr = 0x4E800020;
    private const byte Text = 1, Data = 2, Bss = 3;
    private const uint DolFunction = 0x80004010;   // static section 2 + 0x10
    private const uint DolTable = 0x80006008;      // static section 6 + 0x8

    private static readonly IReadOnlyDictionary<uint, uint> StaticSections = new Dictionary<uint, uint>
    {
        [2] = 0x80004000,
        [6] = 0x80006000,
    };

    private sealed record Reloc(uint Offset, byte Type, uint Index, uint Addend);

    /// <summary>
    /// Writes an RSO in the order the SDK's tools do: header, sections, export and import tables, external
    /// relocations, then the internal relocations last (the part RSOGetFixedSize(rso, 1) leaves out).
    /// Offsets in relocations are relative to the text section; <paramref name="textWords"/> come first.
    /// </summary>
    private static byte[] Rso(
        uint[] textWords,
        uint[] dataWords,
        uint bssSize,
        (Reloc Reloc, bool InData)[] internalRelocs,
        (Reloc Reloc, bool InData)[] externalRelocs,
        string[] imports,
        uint prolog = 0)
    {
        var body = new MemoryStream();
        void Pad(int alignment) { while (body.Length % alignment != 0) body.WriteByte(0); }
        void U32(uint value) { Span<byte> b = stackalloc byte[4]; BinaryPrimitives.WriteUInt32BigEndian(b, value); body.Write(b); }

        body.Write(new byte[0x58]);
        var sectionTable = (uint)body.Length;
        body.Write(new byte[4 * 8]);
        Pad(0x20);
        var textOffset = (uint)body.Length;
        foreach (var word in textWords) U32(word);
        Pad(8);
        var dataOffset = (uint)body.Length;
        foreach (var word in dataWords) U32(word);

        uint Place((Reloc Reloc, bool InData) r) => (r.InData ? dataOffset : textOffset) + r.Reloc.Offset;

        var importNames = new MemoryStream();
        var importNameOffsets = imports.Select(name =>
        {
            var at = (uint)importNames.Length;
            importNames.Write(Encoding.ASCII.GetBytes(name + "\0"));
            return at;
        }).ToArray();

        Pad(4);
        var externalOffset = (uint)body.Length;
        foreach (var r in externalRelocs) { U32(Place(r)); U32(r.Reloc.Index << 8 | r.Reloc.Type); U32(r.Reloc.Addend); }
        var externalSize = (uint)body.Length - externalOffset;
        var importOffset = (uint)body.Length;
        foreach (var at in importNameOffsets) { U32(at); U32(0); U32(0); }
        var importSize = (uint)body.Length - importOffset;
        var importNameOffset = (uint)body.Length;
        body.Write(importNames.ToArray());
        Pad(4);
        var internalOffset = (uint)body.Length;
        foreach (var r in internalRelocs) { U32(Place(r)); U32(r.Reloc.Index << 8 | r.Reloc.Type); U32(r.Reloc.Addend); }
        var internalSize = (uint)body.Length - internalOffset;

        var bytes = body.ToArray();
        void Put(int at, uint value) => BinaryPrimitives.WriteUInt32BigEndian(bytes.AsSpan(at, 4), value);
        Put(0x08, 4);
        Put(0x0C, sectionTable);
        Put(0x18, 1);
        Put(0x1C, bssSize);
        bytes[0x20] = Text; bytes[0x21] = Text; bytes[0x22] = Text; bytes[0x23] = Bss;
        Put(0x24, prolog); Put(0x28, prolog); Put(0x2C, prolog);
        Put(0x30, internalOffset); Put(0x34, internalSize);
        Put(0x38, externalOffset); Put(0x3C, externalSize);
        Put(0x40, importOffset); Put(0x44, 0); Put(0x48, importOffset);
        Put(0x4C, importOffset); Put(0x50, importSize); Put(0x54, importNameOffset);
        Put((int)sectionTable + 8, textOffset); Put((int)sectionTable + 12, (uint)textWords.Length * 4);
        Put((int)sectionTable + 16, dataOffset); Put((int)sectionTable + 20, (uint)dataWords.Length * 4);
        Put((int)sectionTable + 28, bssSize);
        return bytes;
    }

    /// <summary>A .sel: no sections of its own, exports with section-relative values.</summary>
    private static byte[] Sel(params (string Name, uint Value, uint Section)[] exports)
    {
        var names = new MemoryStream();
        var table = new MemoryStream();
        var entry = new byte[16];
        foreach (var (name, value, section) in exports)
        {
            BinaryPrimitives.WriteUInt32BigEndian(entry, (uint)names.Length);
            BinaryPrimitives.WriteUInt32BigEndian(entry.AsSpan(4), value);
            BinaryPrimitives.WriteUInt32BigEndian(entry.AsSpan(8), section);
            table.Write(entry);
            names.Write(Encoding.ASCII.GetBytes(name + "\0"));
        }
        var bytes = new byte[0x58 + table.Length + names.Length];
        BinaryPrimitives.WriteUInt32BigEndian(bytes.AsSpan(0x40), 0x58);
        BinaryPrimitives.WriteUInt32BigEndian(bytes.AsSpan(0x44), (uint)table.Length);
        BinaryPrimitives.WriteUInt32BigEndian(bytes.AsSpan(0x48), (uint)(0x58 + table.Length));
        table.ToArray().CopyTo(bytes, 0x58);
        names.ToArray().CopyTo(bytes, 0x58 + table.Length);
        return bytes;
    }

    private static RsoStaticSymbols Statics() => RsoStaticSymbols.FromSel(
        Sel(("dolFunction", 0x10, 2), ("dolTable", 0x8, 6), ("_SDA_BASE_", 0x80008000, RsoStaticSymbols.AbsoluteSection),
            ("unplaced", 0x4, 9)),
        StaticSections);

    // bl dolFunction; lis/addi r4 = &data[1]; blr. Data: pointer to text+4, pointer to dolTable+8, pointer into BSS.
    private static byte[] Module() => Rso(
        [0x48000001, 0x3C800000, 0x38840000, Blr],
        [0, 0, 0, 0],
        bssSize: 0x40,
        internalRelocs:
        [
            (new Reloc(0x06, 6, Data, 4), false),   // 16-bit fields: the low half of the instruction
            (new Reloc(0x0A, 4, Data, 4), false),
            (new Reloc(0x00, 1, Text, 4), true),
            (new Reloc(0x08, 1, Bss, 0x10), true),
        ],
        externalRelocs:
        [
            (new Reloc(0x00, 10, 0, 0), false),
            (new Reloc(0x04, 1, 1, 8), true),
            (new Reloc(0x0C, 1, 2, 0), true),
        ],
        imports: ["dolFunction", "dolTable", "_SDA_BASE_"],
        prolog: 0x0C);

    private static LinkedRelModule Link(byte[] rso, uint address = Base) =>
        Assert.Single(RelModuleLinker.Link([new RelModulePlacement("m", RelFile.FromRso(rso, 3, Statics()), address)]));

    private static uint Word(LinkedRelModule module, byte section, uint offset) =>
        BinaryPrimitives.ReadUInt32BigEndian(module.Image.Data.AsSpan(
            (int)(module.Rel.Sections[section].FileOffset + offset), 4));

    private static uint ResidentSize(byte[] rso) => BinaryPrimitives.ReadUInt32BigEndian(rso.AsSpan(0x30, 4));

    [Fact]
    public void InternalAndStaticRelocationsResolve()
    {
        var module = Link(Module());
        var text = Base + module.Rel.Sections[Text].FileOffset;
        var data = Base + module.Rel.Sections[Data].FileOffset;

        var call = Word(module, Text, 0);
        Assert.Equal(0x48000001u, call & 0xFC000003u);
        Assert.Equal(DolFunction, unchecked(text + (uint)((int)(call << 6) >> 6 & ~3)));

        var high = (Word(module, Text, 4) & 0xFFFF) << 16;
        var low = (int)(short)(Word(module, Text, 8) & 0xFFFF);
        Assert.Equal(data + 4, unchecked(high + (uint)low));

        Assert.Equal(text + 4, Word(module, Data, 0));
        Assert.Equal(DolTable + 8, Word(module, Data, 4));
        Assert.Equal(0x80008000u, Word(module, Data, 12));
        Assert.Equal([text + 0x0C], module.HeaderEntryPoints);
    }

    [Fact]
    public void BssFollowsTheResidentPartAsTheSdkPlacesIt()
    {
        var rso = Module();
        var module = Link(rso);
        var bssOffset = (ResidentSize(rso) + 0x1F) & ~0x1Fu;

        Assert.Equal(bssOffset, module.Rel.Sections[Bss].FileOffset);
        Assert.Equal(bssOffset + 0x40, module.Rel.ImageSize);
        Assert.Equal(Base + bssOffset + 0x10, Word(module, Data, 8));
        // Relocation tables are not part of the image the module occupies.
        Assert.Equal(ResidentSize(rso), module.Rel.FileSize);
        Assert.True(module.Rel.Sections[Text].Executable);
        Assert.False(module.Rel.Sections[Data].Executable);
    }

    [Fact]
    public void RelocationsFarApartInOneSectionStayInPlace()
    {
        var text = new uint[0x12000 / 4];
        text[^1] = Blr;
        var rso = Rso(text, [0], 0,
            internalRelocs: [(new Reloc(0x0, 1, Data, 0), false), (new Reloc(0x11FF8, 1, Data, 0), false)],
            externalRelocs: [], imports: []);
        var module = Link(rso);
        var data = Base + module.Rel.Sections[Data].FileOffset;
        Assert.Equal(data, Word(module, Text, 0));
        Assert.Equal(data, Word(module, Text, 0x11FF8));
        Assert.Equal(0u, Word(module, Text, 0x8000));
    }

    [Theory]
    [InlineData("missing", "does not export")]
    [InlineData("unplaced", "section_addresses")]
    public void ImportsThatCannotBePlacedAreRejected(string symbol, string message)
    {
        var rso = Rso([Blr], [0], 0, [], [(new Reloc(0, 1, 0, 0), true)], [symbol]);
        Assert.Contains(message, Assert.Throws<InvalidDataException>(() => RelFile.FromRso(rso, 3, Statics())).Message,
            StringComparison.Ordinal);
    }

    [Fact]
    public void ModuleIdZeroIsRejected()
    {
        Assert.Throws<InvalidDataException>(() => RelFile.FromRso(Module(), 0, Statics()));
    }

    [Fact]
    public void ProjectTranslatesRsoModulesAgainstTheSelFile()
    {
        using var workspace = new RsoWorkspace();
        workspace.Run("translate-recursive", $"0x{Entry:X8}", "--project", workspace.Project, "--threads", "1");
        workspace.Run("generate-data-init", "--project", workspace.Project);

        var project = TranslationProjectConfig.Load(workspace.Project);
        var input = Assert.Single(project.Inputs.Rels);
        Assert.Equal("rso", input.Format);
        Assert.Equal(1u, input.ModuleId);

        var text = Base + RelFile.FromRso(Module(), 1, Statics()).Sections[Text].FileOffset;
        var files = Directory.EnumerateFiles(Path.Combine(workspace.Root, "generated"), "*.cpp", SearchOption.AllDirectories).ToArray();
        // Only the header's prolog leads into the module.
        Assert.Contains(files, path => path.Contains($"{text + 0x0C:X8}", StringComparison.OrdinalIgnoreCase));
        Assert.Contains(files, path => path.EndsWith("data_sections_init.cpp", StringComparison.Ordinal));
    }

    private const string StaticBlock =
        "  rso_static:\n    path: static.sel\n    section_addresses:\n      \"2\": \"0x80004000\"\n      \"6\": \"0x80006000\"\n";

    [Theory]
    [InlineData(StaticBlock, "", "inputs.rso_static")]
    [InlineData("      format: rso\n", "      format: rel\n      module_id: 4\n", "module_id is only for RSO")]
    [InlineData("      format: rso\n", "      format: elf\n", "must be 'rel' or 'rso'")]
    public void BadRsoSettingsAreRejected(string find, string replace, string message)
    {
        using var workspace = new RsoWorkspace();
        var text = File.ReadAllText(workspace.Project);
        Assert.Contains(find, text, StringComparison.Ordinal);
        File.WriteAllText(workspace.Project, text.Replace(find, replace, StringComparison.Ordinal));
        Assert.Contains(message, Assert.Throws<InvalidDataException>(() =>
            TranslationProjectConfig.Load(workspace.Project)).Message, StringComparison.Ordinal);
    }

    private sealed class RsoWorkspace : IDisposable
    {
        public RsoWorkspace()
        {
            Directory.CreateDirectory(Path.Combine(Root, "runtime", "src"));
            File.WriteAllText(Path.Combine(Root, "runtime", "src", "stub.cpp"), "int stub() { return 0; }\n");
            Directory.CreateDirectory(Path.Combine(Root, "runtime", "include", "guest_abi"));
            File.WriteAllText(Path.Combine(Root, "runtime", "include", "guest_abi", "guest_versions.inc"),
                "MKW_REGION_RANGE(NtscU, 80000000, 8001FFFF, +0x0)\n");
            var dolText = Enumerable.Repeat(Blr, 8).ToArray();
            File.WriteAllBytes(Path.Combine(Root, "main.dol"), SyntheticDolFactory.CreateBytes(
                Entry, sections: [SyntheticDolFactory.Text(0, Entry, dolText), SyntheticDolFactory.Text(1, 0x80006000, 0, 0, 0, 0)]));
            File.WriteAllBytes(Path.Combine(Root, "module.rso"), Module());
            File.WriteAllBytes(Path.Combine(Root, "static.sel"), Sel(("dolFunction", 0x10, 2), ("dolTable", 0x8, 6),
                ("_SDA_BASE_", 0x80008000, RsoStaticSymbols.AbsoluteSection)));
            File.WriteAllText(Project, """
                schema_version: 1
                project:
                  id: rso-test
                memory:
                  base: 0x80000000
                  size: 0x00020000
                  sda_base: 0x80002000
                  sda2_base: 0x80003000
                inputs:
                  dol:
                    path: main.dol
                  rso_static:
                    path: static.sel
                    section_addresses:
                      "2": "0x80004000"
                      "6": "0x80006000"
                  rels:
                    - path: module.rso
                      format: rso
                      load_address: 0x80010000
                output:
                  root: generated
                """);
        }

        public string Root { get; } = Path.Combine(Path.GetTempPath(), $"translator-rso-{Guid.NewGuid():N}");
        public string Project => Path.Combine(Root, "recomp.yml");

        public void Run(params string[] arguments)
        {
            var run = CliRun.Invoke(Root, arguments);
            Assert.True(run.ExitCode == 0, $"{string.Join(' ', arguments)} failed ({run.ExitCode}):\n{run.Output}\n{run.Error}");
        }

        public void Dispose() => Directory.Delete(Root, recursive: true);
    }
}
