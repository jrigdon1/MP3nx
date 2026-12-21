using Translator.Core.Parsing.Dol;
using Translator.Core.Parsing.Rel;

namespace Translator.Core.Loading;

/// <summary>A REL and the guest address it is translated for.</summary>
public sealed record RelModulePlacement(string Name, RelFile Rel, uint BaseAddress);

/// <summary>A placed REL whose relocations, including those against other modules, are applied.</summary>
public sealed record LinkedRelModule(string Name, RelFile Rel, RelImage Image)
{
    public AddressRange GuestRange(RelSection section) =>
        AddressRange.FromStartAndSize(checked(Image.BaseAddress + section.FileOffset), section.Size);

    public IEnumerable<AddressRange> ExecutableRanges =>
        Rel.Sections.Where(static s => s.Executable && s.FileOffset != 0 && s.Size > 0).Select(GuestRange);

    /// <summary>The functions OSLink's caller reaches through the header rather than through a call.</summary>
    public IEnumerable<uint> HeaderEntryPoints =>
        new[] { Rel.Prolog, Rel.Epilog, Rel.Unresolved }
            .Where(static entry => entry is not null)
            .Select(entry => checked(Image.BaseAddress + Rel.Sections[entry!.Value.Section].FileOffset + entry.Value.Offset))
            .Distinct();
}

/// <summary>Offline equivalent of calling OSLink for every module of a game at pinned addresses.</summary>
public static class RelModuleLinker
{
    public static IReadOnlyList<LinkedRelModule> Link(IReadOnlyList<RelModulePlacement> placements, DolFile? dol = null)
    {
        var byId = new Dictionary<uint, RelModulePlacement>();
        foreach (var placement in placements)
        {
            if (placement.Rel.ModuleId == 0)
            {
                throw new InvalidDataException($"REL '{placement.Name}' has module ID 0, which is reserved for the DOL.");
            }
            if (!byId.TryAdd(placement.Rel.ModuleId, placement))
            {
                throw new InvalidDataException(
                    $"RELs '{byId[placement.Rel.ModuleId].Name}' and '{placement.Name}' share module ID {placement.Rel.ModuleId}.");
            }

            var alignment = Math.Max(4u, placement.Rel.Alignment);
            if (placement.BaseAddress % alignment != 0)
            {
                throw new InvalidDataException(
                    $"REL '{placement.Name}' needs 0x{alignment:X}-byte alignment, but its load address is 0x{placement.BaseAddress:X8}.");
            }
        }

        RejectOverlaps(placements, dol);

        return placements.Select(placement => new LinkedRelModule(
            placement.Name,
            placement.Rel,
            placement.Rel.BuildLinkedImage(placement.BaseAddress, (moduleId, section) =>
            {
                if (!byId.TryGetValue(moduleId, out var target))
                {
                    throw new InvalidDataException(
                        $"REL '{placement.Name}' imports module ID {moduleId}, which is not in inputs.rels.");
                }
                if (section >= target.Rel.Sections.Count)
                {
                    throw new InvalidDataException(
                        $"REL '{placement.Name}' imports section {section} of '{target.Name}', which has {target.Rel.Sections.Count}.");
                }
                return checked(target.BaseAddress + target.Rel.Sections[section].FileOffset);
            }))).ToArray();
    }

    private static void RejectOverlaps(IReadOnlyList<RelModulePlacement> placements, DolFile? dol)
    {
        var ranges = placements
            .Select(p => (p.Name, Start: (ulong)p.BaseAddress, End: (ulong)p.BaseAddress + p.Rel.ImageSize))
            .Concat((dol?.Sections ?? []).Where(static s => s.Size > 0)
                .Select(static s => (Name: $"DOL {s.Name}", Start: (ulong)s.VirtualAddress, End: (ulong)s.VirtualAddress + s.Size)))
            .ToArray();
        for (var i = 0; i < placements.Count; i++)
        {
            for (var j = i + 1; j < ranges.Length; j++)
            {
                if (ranges[i].Start < ranges[j].End && ranges[j].Start < ranges[i].End)
                {
                    throw new InvalidDataException(
                        $"REL '{ranges[i].Name}' (0x{ranges[i].Start:X8}-0x{ranges[i].End:X8}) overlaps " +
                        $"'{ranges[j].Name}' (0x{ranges[j].Start:X8}-0x{ranges[j].End:X8}).");
                }
            }
        }
    }
}
