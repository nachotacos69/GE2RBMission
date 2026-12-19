#!/data/data/com.termux/files/usr/bin/bash
# Run one VitaLoaderRedux import/export at a time to limit Ghidra workspace growth.
set -u
workspace=${HOME}/GE2RB_USA
input=${1:-/storage/emulated/0/GE2RB/PCSE00789_FAGDEC}
out=${workspace}/decompiled
logs=${workspace}/logs
script_dir=${HOME}/GE2RBMission/ghidra_scripts
mkdir -p "$out" "$logs" "${workspace}/tmp"
# eboot first, then modules; each .self.elf lives under bin/ in the FAGDEC tree.
modules=(eboot.bin.elf god.self.elf god_menu.self.elf god_game.self.elf
         god_g998_Result.self.elf god_g999_Base.self.elf missionorder.self.elf
         god_g000_Field.self.elf)
status=0
for module in "${modules[@]}"; do
    if [[ $module == eboot.bin.elf ]]; then file=${input}/${module}; else file=${input}/bin/${module}; fi
    if [[ ! -r $file ]]; then
        printf 'MISSING %s\n' "$file" | tee -a "$logs/module-decompilation.status"
        status=1
        continue
    fi
    stem=${module%.self.elf}; stem=${stem%.elf}
    printf 'START %s %s\n' "$(date -Is)" "$module" | tee -a "$logs/module-decompilation.status"
    VLR_DATABASE_PATH="$workspace/resources/vita-nids-360" \
    GHIDRA_HEADLESS_MAXMEM=512M \
    GHIDRA_HEADLESS_JAVA_OPTIONS="-Djava.io.tmpdir=$workspace/tmp -Xmx512m" \
        "$GHIDRA_INSTALL_DIR/support/analyzeHeadless" "$workspace" GE2RB_USA \
        -import "$file" -loader ArmElfPrxLoader \
        -scriptPath "$script_dir" \
        -preScript PrepareVitaAnalysis.java \
        -postScript ExportVitaAnalysis.java "$out" \
        -analysisTimeoutPerFile 1800 -max-cpu 2 \
        -log "$logs/${stem}.analysis.log" -scriptlog "$logs/${stem}.scripts.log" \
        > "$logs/${stem}.console.log" 2>&1
    rc=$?
    printf '%s %s %s\n' "$([[ $rc == 0 ]] && printf DONE || printf FAILED)" \
        "$(date -Is)" "$module exit=$rc" | tee -a "$logs/module-decompilation.status"
    (( rc == 0 )) || status=1
done
exit "$status"
