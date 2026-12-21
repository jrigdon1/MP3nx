using System.Buffers.Binary;
using Translator.Cli.Configuration;
using Translator.Core.Loading;
using Translator.Core.Parsing.Rel;
using static Translator.Tests.SyntheticRelFactory;

namespace Translator.Tests;

public sealed class RelModuleLinkerTests
{
    private const uint Entry = 0x80004000;
    private const uint CallerBase = 0x80010000;
    private const uint CalleeBase = 0x80018000;
    private const uint Blr = 0x4E800020;

    // r3 = callee(r3) + *calleeData, with the call and the data address filled in by relocations.
    private static readonly uint[] CallerText =
    [
        0x9421FFF0, 0x7C0802A6, 0x90010014, 0x48000001, 0x3C800000, 0x80840000,
        0x7C632214, 0x80010014, 0x7C0803A6, 0x38210010, Blr
    ];

    private static byte[] Caller(uint calleeId = 7) => CreateBytes(5, CallerText, [0u], relocations:
    [
        new(calleeId, Text, 0x0C, 10, Text, 0),
        new(calleeId, Text, 0x12, 6, Data, 4),
        new(calleeId, Text, 0x16, 4, Data, 4),
        new(0, Data, 0, 1, 0, Entry)
    ]);

    // The second word of data is what the caller loads; the first points back into the caller.
    private static byte[] Callee() => CreateBytes(7, [0x3863000A, Blr], [0u, 100u], bssSize: 0x40, relocations:
    [
        new(5, Data, 0, 1, Text, 4)
    ]);

    private static RelModulePlacement Place(string name, byte[] bytes, uint address)
    {
        var path = Path.Combine(Path.GetTempPath(), $"rel-{Guid.NewGuid():N}.rel");
        File.WriteAllBytes(path, bytes);
        try { return new RelModulePlacement(name, RelFile.Load(path), address); }
        finally { File.Delete(path); }
    }

    private static uint SectionAddress(LinkedRelModule module, byte section) =>
        module.GuestRange(module.Rel.Sections[section]).Start;

    private static uint Word(LinkedRelModule module, byte section, uint offset) =>
        BinaryPrimitives.ReadUInt32BigEndian(module.Image.Data.AsSpan(
            (int)(SectionAddress(module, section) - module.Image.BaseAddress + offset), 4));

    [Fact]
    public void ModulesResolveEachOthersSectionsByModuleId()
    {
        var modules = RelModuleLinker.Link([Place("caller", Caller(), CallerBase), Place("callee", Callee(), CalleeBase)]);
        var (caller, callee) = (modules[0], modules[1]);

        var call = Word(caller, Text, 0x0C);
        Assert.Equal(0x48000001u, call & 0xFC000003u);
        Assert.Equal(SectionAddress(callee, Text), SectionAddress(caller, Text) + 0x0C + (call & 0x03FFFFFCu));

        var high = (Word(caller, Text, 0x10) & 0xFFFF) << 16;
        var low = (int)(short)(Word(caller, Text, 0x14) & 0xFFFF);
        Assert.Equal(SectionAddress(callee, Data) + 4, unchecked(high + (uint)low));

        Assert.Equal(Entry, Word(caller, Data, 0));
        Assert.Equal(SectionAddress(caller, Text) + 4, Word(callee, Data, 0));
        Assert.Equal([SectionAddress(caller, Text)], caller.HeaderEntryPoints);
    }

    [Theory]
    [InlineData(5, 0x80016655u, 0x80010000u)]  // HI keeps the plain upper half
    [InlineData(6, 0x80016655u, 0x80010000u)]
    [InlineData(5, 0x80018000u, 0x80010000u)]
    [InlineData(6, 0x80018000u, 0x80020000u)]  // HA rounds up for the signed low half
    [InlineData(3, 0x80016655u, 0x66550000u)]
    [InlineData(1, 0x80016655u, 0x80016655u)]
    public void AbsoluteRelocationsPatchTheirField(byte type, uint target, uint expected)
    {
        var module = Assert.Single(RelModuleLinker.Link(
            [Place("m", CreateBytes(5, [Blr], [0u], relocations: [new(0, Data, 0, type, 0, target)]), CallerBase)]));
        Assert.Equal(expected, Word(module, Data, 0));
    }

    [Fact]
    public void ConditionalBranchRelocationKeepsTheConditionAndLinkBits()
    {
        var module = Assert.Single(RelModuleLinker.Link(
            [Place("m", CreateBytes(5, [0x41820001, Blr, Blr], [0u], relocations: [new(5, Text, 0, 11, Text, 8)]), CallerBase)]));
        Assert.Equal(0x41820009u, Word(module, Text, 0));
    }

    [Fact]
    public void BranchThatCannotReachIsRejected()
    {
        var error = Assert.Throws<InvalidDataException>(() => RelModuleLinker.Link(
            [Place("caller", Caller(), CallerBase), Place("callee", Callee(), 0x90000000)]));
        Assert.Contains("cannot reach", error.Message, StringComparison.Ordinal);
    }

    [Fact]
    public void BadModuleSetsAreRejected()
    {
        void Rejects(string message, params RelModulePlacement[] modules) =>
            Assert.Contains(message, Assert.Throws<InvalidDataException>(() => RelModuleLinker.Link(modules)).Message, StringComparison.Ordinal);

        Rejects("imports module ID 9", Place("caller", Caller(calleeId: 9), CallerBase));
        Rejects("share module ID 7", Place("a", Callee(), CallerBase), Place("b", Callee(), CalleeBase));
        Rejects("overlaps", Place("caller", Caller(), CallerBase), Place("callee", Callee(), CallerBase + 0x20));
        Rejects("alignment", Place("caller", Caller(), CallerBase + 4));
        Rejects("module ID 0", Place("zero", CreateBytes(0, [Blr], [0u]), CallerBase));
    }

    [Fact]
    public void BssOverlapWithTheNextModuleIsRejected()
    {
        var first = Place("first", CreateBytes(5, [Blr], [0u], bssSize: 0x1000), CallerBase);
        var second = Place("second", CreateBytes(7, [Blr], [0u]), CallerBase + 0x800);
        Assert.Contains("overlaps", Assert.Throws<InvalidDataException>(() => RelModuleLinker.Link([first, second])).Message, StringComparison.Ordinal);
    }

    [Fact]
    public void ModuleOverTheDolIsRejected()
    {
        var dol = SyntheticDolFactory.Create(Entry, sections: [SyntheticDolFactory.Text(0, Entry, Blr, Blr)]);
        Assert.Contains("DOL", Assert.Throws<InvalidDataException>(() =>
            RelModuleLinker.Link([Place("m", CreateBytes(5, [Blr], [0u]), Entry)], dol)).Message, StringComparison.Ordinal);
    }

    [Fact]
    public void VersionOneHeaderHasNoAlignmentFields()
    {
        // At 0x40 a version 1 file already holds its section table.
        var module = Place("v1", CreateBytes(5, [Blr], [0u], bssSize: 0x40, version: 1), CallerBase);
        Assert.Equal(0u, module.Rel.Alignment);
        Assert.Single(RelModuleLinker.Link([module]));
    }

    [Fact]
    public void ProjectTranslatesAndEmbedsEveryModule()
    {
        using var workspace = new ModuleWorkspace();

        workspace.Run("translate-recursive", $"0x{Entry:X8}", "--project", workspace.Project, "--threads", "1");
        workspace.Run("generate-data-init", "--project", workspace.Project);

        var project = TranslationProjectConfig.Load(workspace.Project);
        var modules = RelModuleLinker.Link([.. project.Inputs.Rels.Select(
            static rel => new RelModulePlacement(rel.Path, RelFile.Load(rel.Path), rel.LoadAddress))]);
        var sources = Directory.EnumerateFiles(Path.Combine(workspace.Root, "generated"), "*.cpp", SearchOption.AllDirectories)
            .ToDictionary(static path => path, File.ReadAllText);
        // Neither module is called from the DOL: only their headers lead to them.
        foreach (var module in modules)
        {
            Assert.Contains(sources.Keys, path => path.Contains($"{SectionAddress(module, Text):X8}", StringComparison.OrdinalIgnoreCase));
        }
        var data = sources.Single(static pair => pair.Key.EndsWith("data_sections_init.cpp", StringComparison.Ordinal)).Value;
        Assert.Contains($"kData_module_a_{CallerBase:X8}", data, StringComparison.Ordinal);
        Assert.Contains($"kData_module_a_{CalleeBase:X8}", data, StringComparison.Ordinal);
    }

    [Fact]
    public void SingleAndMultipleModuleSettingsCannotBeMixed()
    {
        using var workspace = new ModuleWorkspace();
        File.WriteAllText(workspace.Project, File.ReadAllText(workspace.Project).Replace(
            "  rels:", "  rel:\n    path: module-a.rel\n    load_address: 0x80010000\n  rels:", StringComparison.Ordinal));
        Assert.Contains("not both", Assert.Throws<InvalidDataException>(() =>
            TranslationProjectConfig.Load(workspace.Project)).Message, StringComparison.Ordinal);
    }

    /// <summary>A DOL and two modules whose file names reduce to the same C++ identifier.</summary>
    private sealed class ModuleWorkspace : IDisposable
    {
        public ModuleWorkspace()
        {
            Directory.CreateDirectory(Path.Combine(Root, "runtime", "src"));
            File.WriteAllText(Path.Combine(Root, "runtime", "src", "stub.cpp"), "int stub() { return 0; }\n");
            Directory.CreateDirectory(Path.Combine(Root, "runtime", "include", "guest_abi"));
            File.WriteAllText(Path.Combine(Root, "runtime", "include", "guest_abi", "guest_versions.inc"),
                "MKW_REGION_RANGE(NtscU, 80000000, 8001FFFF, +0x0)\n");
            File.WriteAllBytes(Path.Combine(Root, "main.dol"), SyntheticDolFactory.CreateBytes(
                Entry, sections: [SyntheticDolFactory.Text(0, Entry, 0x38630001, Blr)]));
            File.WriteAllBytes(Path.Combine(Root, "module-a.rel"), Caller());
            File.WriteAllBytes(Path.Combine(Root, "module_a.rel"), Callee());
            File.WriteAllText(Project, """
                schema_version: 1
                project:
                  id: modules-test
                memory:
                  base: 0x80000000
                  size: 0x00020000
                  sda_base: 0x80002000
                  sda2_base: 0x80003000
                inputs:
                  dol:
                    path: main.dol
                  rels:
                    - path: module-a.rel
                      load_address: 0x80010000
                    - path: module_a.rel
                      load_address: 0x80018000
                output:
                  root: generated
                """);
        }

        public string Root { get; } = Path.Combine(Path.GetTempPath(), $"translator-modules-{Guid.NewGuid():N}");
        public string Project => Path.Combine(Root, "recomp.yml");

        public void Run(params string[] arguments)
        {
            var run = CliRun.Invoke(Root, arguments);
            Assert.True(run.ExitCode == 0, $"{string.Join(' ', arguments)} failed ({run.ExitCode}):\n{run.Output}\n{run.Error}");
        }

        public void Dispose() => Directory.Delete(Root, recursive: true);
    }
}
