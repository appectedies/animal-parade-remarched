// List every reference to the given addresses (hex), with the function each one is in.
// @category AnimalParade
import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.Reference;

public class APXrefs extends GhidraScript {
    @Override
    public void run() throws Exception {
        for (String arg : getScriptArgs()) {
            StringBuilder sb = new StringBuilder("== refs to " + arg + "\n");
            for (Reference r : getReferencesTo(toAddr(Long.parseLong(arg, 16)))) {
                Function f = getFunctionContaining(r.getFromAddress());
                sb.append("  ").append(r.getFromAddress()).append(" ").append(r.getReferenceType())
                  .append(" in ").append(f == null ? "?" : f.getName()).append("\n");
            }
            println(sb.toString());
        }
    }
}
