// Decompile the functions containing the given addresses (hex), plus their callers.
//   analyzeHeadless ghidra AnimalParade -process main.elf -noanalysis -readOnly \
//     -scriptPath tools/ghidra_scripts -postScript APDecompile.java 8020bd38 801d6be4
// @category AnimalParade
import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.Reference;

public class APDecompile extends GhidraScript {
    @Override
    public void run() throws Exception {
        DecompInterface d = new DecompInterface();
        d.openProgram(currentProgram);
        for (String arg : getScriptArgs()) {
            Function f = getFunctionContaining(toAddr(Long.parseLong(arg, 16)));
            if (f == null) { println("== no function at " + arg); continue; }
            StringBuilder callers = new StringBuilder();
            for (Reference r : getReferencesTo(f.getEntryPoint()))
                callers.append(" ").append(r.getFromAddress());
            DecompileResults res = d.decompileFunction(f, 60, monitor);
            println("== " + f.getName() + " @ " + f.getEntryPoint() + "  callers:" + callers + "\n"
                    + (res.decompileCompleted() ? res.getDecompiledFunction().getC() : res.getErrorMessage()));
        }
        d.dispose();
    }
}
