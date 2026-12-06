// Phase 0 survey of main.dol (see PORT-PLAN.md): writes ghidra/functions.tsv (address, size, paired-single
// instructions, indirect jumps, indirect calls, name) and ghidra/strings.tsv (every string a function
// refers to: function address, string address, text), then prints totals.
// @category AnimalParade
import ghidra.app.script.GhidraScript;
import ghidra.program.model.data.StringDataInstance;
import ghidra.program.model.listing.*;
import ghidra.program.model.mem.MemoryBlock;
import ghidra.program.model.symbol.Reference;

import java.io.File;
import java.io.PrintWriter;

public class APStats extends GhidraScript {
    @Override
    public void run() throws Exception {
        File dir = getProgramFile().getParentFile();
        String out = getScriptArgs().length > 0 ? getScriptArgs()[0] : "ghidra";
        long funcs = 0, bytes = 0, ps = 0, psFuncs = 0, bctr = 0, bctrl = 0;
        try (PrintWriter w = new PrintWriter(new File(out, "functions.tsv"))) {
            w.println("address\tsize\tpaired_single\tbctr\tbctrl\tname");
            for (Function f : currentProgram.getFunctionManager().getFunctions(true)) {
                long size = f.getBody().getNumAddresses();
                int p = 0, j = 0, c = 0;
                for (Instruction i : currentProgram.getListing().getInstructions(f.getBody(), true)) {
                    String m = i.getMnemonicString().toLowerCase();
                    if (m.startsWith("ps_") || m.startsWith("psq_")) p++;
                    else if (m.startsWith("bctrl")) c++;
                    else if (m.startsWith("bctr")) j++;
                }
                w.printf("%s\t%d\t%d\t%d\t%d\t%s%n", f.getEntryPoint(), size, p, j, c, f.getName());
                funcs++; bytes += size; ps += p; bctr += j; bctrl += c;
                if (p > 0) psFuncs++;
            }
        }
        try (PrintWriter w = new PrintWriter(new File(out, "strings.tsv"))) {
            for (Data d : currentProgram.getListing().getDefinedData(true)) {
                if (!d.hasStringValue()) continue;
                String s = StringDataInstance.getStringDataInstance(d).getStringValue();
                if (s == null) continue;
                s = s.replace("\t", "\\t").replace("\n", "\\n");
                for (Reference r : getReferencesTo(d.getAddress())) {
                    Function f = getFunctionContaining(r.getFromAddress());
                    w.printf("%s\t%s\t%s%n", f == null ? "-" : f.getEntryPoint().toString(), d.getAddress(), s);
                }
            }
        }
        long text = 0;
        for (MemoryBlock b : currentProgram.getMemory().getBlocks())
            if (b.isExecute()) text += b.getSize();
        println(String.format("APSTATS functions=%d bytes_in_functions=%d executable_bytes=%d paired_single=%d " +
                "functions_with_ps=%d bctr=%d bctrl=%d", funcs, bytes, text, ps, psFuncs, bctr, bctrl));
    }
}
