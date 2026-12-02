// Export function boundaries and the import address table for the recompiler.
// Usage (headless): -postScript ExportAnalysis.java <output dir>
//@category Recomp

import java.io.File;
import java.io.PrintWriter;

import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.AddressSetView;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.Reference;

public class ExportAnalysis extends GhidraScript {

	@Override
	protected void run() throws Exception {
		File outDir = new File(getScriptArgs()[0]);
		outDir.mkdirs();

		int count = 0;
		try (PrintWriter out = new PrintWriter(new File(outDir, "functions.csv"))) {
			out.println("entry,end,size,ranges,thunk,convention,name");
			for (Function f : currentProgram.getFunctionManager().getFunctions(true)) {
				AddressSetView body = f.getBody();
				out.printf("%s,%s,%d,%d,%b,%s,%s%n", f.getEntryPoint(), body.getMaxAddress(),
					body.getNumAddresses(), body.getNumAddressRanges(), f.isThunk(),
					f.getCallingConventionName(), f.getName());
				count++;
			}
		}

		int imports = 0;
		try (PrintWriter out = new PrintWriter(new File(outDir, "imports.csv"))) {
			out.println("iat_slot,library,name");
			for (Function f : currentProgram.getFunctionManager().getExternalFunctions()) {
				String lib = f.getExternalLocation().getLibraryName();
				for (Reference r : getReferencesTo(f.getEntryPoint())) {
					out.printf("%s,%s,%s%n", r.getFromAddress(), lib, f.getName());
					imports++;
				}
			}
		}

		println("Exported " + count + " functions and " + imports + " import slots to " + outDir);
	}
}
