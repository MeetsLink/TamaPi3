"""Common AOT pipeline for native builds and browser workers."""
from .generate import (
    collect, generate_project_files, select_hot_bus_sites, select_hot_pages,
    select_hot_ram_registers, select_hot_ram_returns, select_ram_waits,
)
from .menu import top_level_menu_rows


def translate_project(args, data, base, records, profile, tuned, register_state):
    entries = getattr(args, "entry", [])
    dispatch_entries = set()
    ram_tables = []
    literal_transfers = []
    instructions, issues = collect(data, base, records, static=not args.trace_only, entry_points=entries,
                                   dispatch_entries=dispatch_entries, ram_dispatch_tables=ram_tables,
                                   literal_transfers=literal_transfers)
    hot_bus = select_hot_bus_sites(instructions, records)
    hot_pages = select_hot_pages(records, args.code_page_shift)
    cached_registers = (select_hot_ram_registers(instructions, records, args.code_page_shift)
                        if register_state == "hot-ram" else {})
    return_targets = select_hot_ram_returns(instructions, records, hot_bus) if register_state == "hot-ram" else {}
    ram_waits = select_ram_waits(instructions, records, base, base + len(data))
    grouping = getattr(args, "code_grouping", "pages")
    menu_rows = top_level_menu_rows(data, base)
    compact_rom_pages = set()
    if (menu_rows or profile != "idl") and not args.trace_only:
        traced_pages = {record["pc"] >> args.code_page_shift for record in records if "pc" in record}
        if tuned or profile in ("4u", "4u-plus"):
            # A brief bootstrap visit can pull an entire large ROM region
            # onto the fast path. Leave room for the session and its ROM
            # cache as menu discovery brings in more cold callbacks.
            traced_pages = hot_pages | {pc >> args.code_page_shift for pc in hot_bus}
        compact_rom_pages = {pc >> args.code_page_shift for pc, _ in instructions if pc >= base} - traced_pages
    scan_entries = set()
    field_entries = set()
    palette_entries = set()
    fuse_fields = getattr(args, "batch_ram_field_tests", None)
    if fuse_fields is None:
        fuse_fields = tuned or profile == "4u"
    generated = generate_project_files(data, base, instructions, args.code_page_shift, register_state != "locals",
                                       dispatch_entries=dispatch_entries, hot_bus=hot_bus, ram_waits=ram_waits,
                                       grouping=grouping, cached_registers=cached_registers, return_targets=return_targets,
                                       compact_rom_pages=compact_rom_pages,
                                       inline_lcd=args.inline_hle and not getattr(args, "profile_native", False),
                                       fuse_field_tests=fuse_fields,
                                       fuse_palette=tuned or getattr(args, "batch_indexed_lcd", False),
                                       scan_entries=scan_entries, field_entries=field_entries, palette_entries=palette_entries)
    if tuned or profile == "4u":
        # Boot spends much of its time waiting in ROM. The validated RAM
        # sprite scans dominate interactive redraws even on a short trace.
        hot_pages.update(pc >> args.code_page_shift for pc in scan_entries)
    return (generated, instructions, issues, dispatch_entries, ram_tables, literal_transfers,
            hot_bus, hot_pages, cached_registers, return_targets, ram_waits, grouping, menu_rows,
            compact_rom_pages, scan_entries, field_entries, palette_entries)
