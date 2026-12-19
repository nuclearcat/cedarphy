// Ghidra headless script: decompile named functions to files.
// Usage (see analysis/ghidra.sh):
//   -postScript Decomp.java <output dir> <function> [<function> ...]
// With no function names, every function is written.
// Output is analysis material; keep it under build/.
import java.io.File;
import java.io.PrintWriter;
import java.util.ArrayList;
import java.util.List;

import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.Function;
import ghidra.program.model.address.Address;
import ghidra.program.model.mem.MemoryBlock;
import ghidra.program.model.symbol.Symbol;

import java.util.regex.Matcher;
import java.util.regex.Pattern;

public class Decomp extends GhidraScript {
    // Replace references to literal-pool words (DAT_<addr>, PTR_<name>_<addr>)
    // in code sections by the word's value, or by the symbol it points to.
    private String literals(String c) {
        Matcher m = Pattern.compile("\\b(?:DAT|PTR_\\w+?)_([0-9a-f]{8})\\b").matcher(c);
        StringBuilder out = new StringBuilder();
        while (m.find()) {
            String rep = m.group();
            try {
                Address a = toAddr(Long.parseLong(m.group(1), 16));
                MemoryBlock b = currentProgram.getMemory().getBlock(a);
                if (b != null && b.isExecute()) {
                    long v = currentProgram.getMemory().getInt(a) & 0xffffffffL;
                    Symbol s = getSymbolAt(toAddr(v));
                    rep = (s != null && !s.isDynamic()) ? "&" + s.getName() : String.format("0x%08x", v);
                }
            } catch (Exception e) {
                // leave the reference as it is
            }
            m.appendReplacement(out, Matcher.quoteReplacement(rep));
        }
        m.appendTail(out);
        return out.toString();
    }

    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        if (args.length < 1) {
            throw new IllegalArgumentException("output directory required");
        }
        // Literal pools sit in the code sections. Marking those read-only
        // lets the decompiler show literal values instead of references.
        for (MemoryBlock b : currentProgram.getMemory().getBlocks()) {
            if (b.isExecute() && b.isWrite()) {
                b.setWrite(false);
            }
        }
        File dir = new File(args[0]);
        dir.mkdirs();
        List<Function> todo = new ArrayList<>();
        if (args.length == 1) {
            for (Function f : currentProgram.getFunctionManager().getFunctions(true)) {
                todo.add(f);
            }
        } else {
            for (int i = 1; i < args.length; i++) {
                List<Function> found = getGlobalFunctions(args[i]);
                if (found.isEmpty()) {
                    println("not found: " + args[i]);
                }
                todo.addAll(found);
            }
        }
        DecompInterface d = new DecompInterface();
        d.openProgram(currentProgram);
        int ok = 0;
        for (Function f : todo) {
            DecompileResults r = d.decompileFunction(f, 120, monitor);
            String name = f.getName().replaceAll("[^A-Za-z0-9_.]", "_");
            try (PrintWriter w = new PrintWriter(new File(dir, name + ".c"))) {
                w.println("// " + f.getName() + " @ " + f.getEntryPoint());
                if (r.decompileCompleted()) {
                    w.print(literals(r.getDecompiledFunction().getC()));
                    ok++;
                } else {
                    w.println("// decompilation failed: " + r.getErrorMessage());
                }
            }
        }
        println("decompiled " + ok + " of " + todo.size() + " functions into " + dir);
    }
}
