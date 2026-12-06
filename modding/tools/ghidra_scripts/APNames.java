// Name functions from a CSV of "name",ADDRESS,size lines (NWiiRecomp's sdk_symbols.csv, made with
// Dolphin's signature database). Only functions still called FUN_xxxxxxxx are renamed; the library and
// file the signature came from (after the tab in the name) goes into the function's comment.
// @category AnimalParade
import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.SourceType;

import java.nio.file.Files;
import java.nio.file.Path;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

public class APNames extends GhidraScript {
    @Override
    public void run() throws Exception {
        Pattern row = Pattern.compile("^\"([^\"]*)\",([0-9A-Fa-f]{8}),(\\d+)");
        int named = 0, skipped = 0;
        for (String line : Files.readAllLines(Path.of(getScriptArgs()[0]))) {
            Matcher m = row.matcher(line);
            if (!m.find()) continue;
            String[] parts = m.group(1).split("\t", 2);
            String name = parts[0].trim().replaceAll("[^A-Za-z0-9_]", "_");
            Function f = getFunctionAt(toAddr(Long.parseLong(m.group(2), 16)));
            if (f == null) f = createFunction(toAddr(Long.parseLong(m.group(2), 16)), null);
            if (f == null || !f.getName().startsWith("FUN_")) { skipped++; continue; }
            f.setName(name, SourceType.IMPORTED);
            if (parts.length > 1) f.setComment("SDK: " + parts[1].trim());
            named++;
        }
        println("APNAMES named=" + named + " skipped=" + skipped);
    }
}
