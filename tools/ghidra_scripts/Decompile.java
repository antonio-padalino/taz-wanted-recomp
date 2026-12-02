// Print Ghidra's C decompilation of functions.
// Usage (headless): -postScript Decompile.java <out file> <hex addr> [<hex addr> ...]
//@category Recomp

import java.io.File;
import java.io.PrintWriter;

import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;

public class Decompile extends GhidraScript {

	@Override
	protected void run() throws Exception {
		String[] args = getScriptArgs();
		DecompInterface ifc = new DecompInterface();
		ifc.openProgram(currentProgram);
		try (PrintWriter out = new PrintWriter(new File(args[0]))) {
			for (int i = 1; i < args.length; i++) {
				Address a = toAddr(Long.parseLong(args[i].replace("0x", ""), 16));
				Function f = getFunctionContaining(a);
				if (f == null) {
					f = createFunction(a, null);
				}
				if (f == null) {
					out.println("// no function at " + args[i]);
					continue;
				}
				DecompileResults r = ifc.decompileFunction(f, 120, monitor);
				out.println("// ---- " + f.getName() + " @ " + f.getEntryPoint());
				out.println(r.decompileCompleted() ? r.getDecompiledFunction().getC() : "// failed: " + r.getErrorMessage());
			}
		}
		ifc.dispose();
	}
}
