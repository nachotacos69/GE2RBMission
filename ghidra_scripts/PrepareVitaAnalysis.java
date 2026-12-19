// Configure VitaLoaderRedux analysis without disturbing import thunk names.
// @category Vita
import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.Program;

public class PrepareVitaAnalysis extends GhidraScript {
    @Override
    protected void run() throws Exception {
        if (!currentProgram.getLanguageID().toString().equals("ARM:LE:32:v7"))
            throw new IllegalArgumentException("Expected Vita ARMv7 program");
        var options = currentProgram.getOptions(Program.ANALYSIS_PROPERTIES);
        options.setBoolean("Demangler GNU", false);
        options.setBoolean("NID Resolution.Delete old names", false);
        options.setEnum("NID Resolution.Database",
            vitaloaderredux.analyzer.NIDAnalyzer.DatabaseSource.Environment);
        println("Vita analysis: " + currentProgram.getName() + " base=" + currentProgram.getImageBase());
    }
}
