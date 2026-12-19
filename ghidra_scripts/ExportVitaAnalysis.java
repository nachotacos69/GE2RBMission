// Export bounded-memory pseudocode, NIDs, function coverage and string references.
// @category Vita
import java.io.BufferedWriter;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileOptions;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.address.AddressSet;
import ghidra.program.model.listing.Data;
import ghidra.program.model.listing.Function;
import vitaloaderredux.loader.ArmElfPrxLoader;

public class ExportVitaAnalysis extends GhidraScript {
    private String clean(Object value) {
        return String.valueOf(value).replace("\t", " ").replace("\r", " ").replace("\n", "\\n");
    }

    @Override
    protected void run() throws Exception {
        String[] args = getScriptArgs();
        if (args.length != 1) throw new IllegalArgumentException("Usage: ExportVitaAnalysis.java output-directory");
        if (!ArmElfPrxLoader.isArmExecutable(currentProgram))
            throw new IllegalArgumentException("Import using VitaLoaderRedux first");
        Path root = Path.of(args[0]);
        Files.createDirectories(root);
        String name = currentProgram.getName();
        int count = 0, failed = 0, thunks = 0, names = 0;
        AddressSet bodies = new AddressSet();
        DecompInterface decompiler = new DecompInterface();
        DecompileOptions options = new DecompileOptions();
        options.setPRECommentIncluded(true);
        decompiler.setOptions(options);
        decompiler.toggleSyntaxTree(false);
        if (!decompiler.openProgram(currentProgram)) throw new Exception(decompiler.getLastMessage());
        Path temporary = root.resolve(name + ".c.tmp");
        try (BufferedWriter c = Files.newBufferedWriter(temporary);
             BufferedWriter functions = Files.newBufferedWriter(root.resolve(name + ".functions.tsv"))) {
            c.write("// Ghidra ARMv7 pseudocode; not original source or a buildable port.\n");
            c.write("// " + name + " SHA256=" + currentProgram.getExecutableSHA256() +
                " base=" + currentProgram.getImageBase() + "\n");
            functions.write("address\tname\tbody_bytes\tthumb\tthunk\tstatus\terror\n");
            for (Function function : currentProgram.getFunctionManager().getFunctions(true)) {
                monitor.checkCancelled();
                Address address = function.getEntryPoint();
                bodies.add(function.getBody());
                var result = decompiler.decompileFunction(function, 60, monitor);
                boolean ok = result.decompileCompleted() && result.getDecompiledFunction() != null;
                c.write("\n// " + address + " " + function.getName(true) + "\n");
                if (ok) c.write(result.getDecompiledFunction().getC());
                else {
                    failed++;
                    c.write("// DECOMPILATION FAILED: " + clean(result.getErrorMessage()) + "\n");
                    for (var instruction : currentProgram.getListing().getInstructions(function.getBody(), true))
                        c.write("// " + instruction.getAddress() + " " + instruction + "\n");
                }
                functions.write(address + "\t" + clean(function.getName(true)) + "\t" +
                    function.getBody().getNumAddresses() + "\t" +
                    currentProgram.getProgramContext().getValue(currentProgram.getRegister("TMode"), address, false) +
                    "\t" + function.isThunk() + "\t" + (ok ? "decompiled" : "assembly-fallback") +
                    "\t" + clean(result.getErrorMessage()) + "\n");
                count++;
                if (function.isThunk()) thunks++;
            }
        } finally { decompiler.dispose(); }
        Files.move(temporary, root.resolve(name + ".c"), StandardCopyOption.REPLACE_EXISTING);
        int imports = 0, exports = 0;
        try (BufferedWriter nids = Files.newBufferedWriter(root.resolve(name + ".nids.tsv"))) {
            nids.write("program\tsha256\tdirection\tkind\tlibrary\tnid\taddress\tname\n");
            var map = ArmElfPrxLoader.getImportExportPropertyMap(currentProgram);
            Address address = map.getFirstPropertyAddress();
            while (address != null) {
                var item = map.get(address);
                var symbol = currentProgram.getSymbolTable().getPrimarySymbol(address);
                Function resolvedFunction = currentProgram.getFunctionManager().getFunctionAt(address);
                String resolvedName = resolvedFunction != null ? resolvedFunction.getName(true) :
                    (symbol == null ? "" : symbol.getName(true));
                nids.write(name + "\t" + currentProgram.getExecutableSHA256() + "\t" + item.getType() +
                    "\t" + item.getKind() + "\t" + clean(item.getLibraryName()) + "\t" +
                    String.format("0x%08X", item.getNID()) + "\t" + address + "\t" +
                    clean(resolvedName) + "\n");
                if (!resolvedName.matches(".*_[0-9A-Fa-f]{8}$")) names++;
                if (item.getType().toString().equals("IMPORT")) imports++; else exports++;
                address = map.getNextPropertyAddress(address);
            }
        }
        try (BufferedWriter strings = Files.newBufferedWriter(root.resolve(name + ".strings.tsv"))) {
            strings.write("address\tvalue\treferences\n");
            for (Data data : currentProgram.getListing().getDefinedData(true)) {
                if (!data.hasStringValue()) continue;
                StringBuilder refs = new StringBuilder();
                for (var reference : currentProgram.getReferenceManager().getReferencesTo(data.getAddress())) {
                    if (refs.length() > 0) refs.append(',');
                    refs.append(reference.getFromAddress());
                }
                strings.write(data.getAddress() + "\t" + clean(data.getValue()) + "\t" + refs + "\n");
            }
        }
        try (BufferedWriter report = Files.newBufferedWriter(root.resolve(name + ".analysis.txt"))) {
            report.write("SHA256=" + currentProgram.getExecutableSHA256() + "\nLanguage=" +
                currentProgram.getLanguageID() + "\nBase=" + currentProgram.getImageBase() + "\n");
            report.write("functions=" + count + " thunks=" + thunks + " decompile_failures=" + failed +
                " imports=" + imports + " exports=" + exports + " resolved_nids=" + names + "\n");
            for (var block : currentProgram.getMemory().getBlocks()) {
                report.write(block.getName() + " " + block.getStart() + "-" + block.getEnd() +
                    " size=" + block.getSize() + " execute=" + block.isExecute() + "\n");
                if (block.isExecute()) {
                    AddressSet range = new AddressSet(block.getStart(), block.getEnd());
                    long instructions = 0, owned = 0;
                    for (var instruction : currentProgram.getListing().getInstructions(range, true)) {
                        instructions += instruction.getLength();
                        if (bodies.contains(instruction.getAddress())) owned += instruction.getLength();
                    }
                    report.write("instruction_bytes=" + instructions + " in_functions=" + owned +
                        " (segment also contains literal pools and tables)\n");
                }
            }
            var relocations = currentProgram.getRelocationTable().getRelocations();
            java.util.Map<String,Integer> status = new java.util.TreeMap<>();
            while (relocations.hasNext()) status.merge(relocations.next().getStatus().toString(), 1, Integer::sum);
            report.write("Ghidra_relocation_table=" + status + " (loader may apply relocations directly)\n");
            var bookmarks = currentProgram.getBookmarkManager().getBookmarksIterator("Error");
            while (bookmarks.hasNext()) {
                var bookmark = bookmarks.next();
                report.write("ERROR " + bookmark.getAddress() + " " + clean(bookmark.getComment()) + "\n");
            }
        }
        println("VITA_EXPORT " + name + " functions=" + count + " failures=" + failed +
            " imports=" + imports + " exports=" + exports + " resolved_nids=" + names);
    }
}
