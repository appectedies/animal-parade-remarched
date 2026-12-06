// Pre-analysis setup for main.dol (USA RBIEE9): small-data base registers r2 / r13 for the whole program.
// @category AnimalParade
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.lang.Register;
import ghidra.program.model.listing.ProgramContext;
import java.math.BigInteger;

public class APSetup extends GhidraScript {
    @Override
    public void run() throws Exception {
        ProgramContext ctx = currentProgram.getProgramContext();
        Address lo = toAddr(0x80004000L), hi = toAddr(0x806ba677L);
        Register r2 = currentProgram.getRegister("r2"), r13 = currentProgram.getRegister("r13");
        ctx.setValue(r2, lo, hi, BigInteger.valueOf(0x806bce60L));
        ctx.setValue(r13, lo, hi, BigInteger.valueOf(0x806ba620L));
        println("r2/r13 set");
    }
}
