# REAPER VST3 checks / REAPER VST3 próbák

Open a copy of a MIDI-only RPP in a new tab. Add one VDX7 VST3 per track,
load your own original DX7 Mk I v1.8 ROM and select the same voice on each
track. These templates reconstruct MIDI items from the September and October
2026 sessions. Configure plugin settings locally. Record the build, host, OS,
sample rate, buffer, voice and render bounds for each run.

Nyisd meg a csak MIDI-t tartalmazó RPP másolatát új lapon. Sávonként adj hozzá
egy VDX7 VST3-at, töltsd be a saját eredeti DX7 Mk I v1.8 ROM-odat, és válaszd
ugyanazt a hangszínt. A sablonok a 2026. szeptemberi és októberi próbák MIDI
anyagából készültek. A plugin beállításait helyben add meg. Jegyezd fel a buildet,
a hostot, a rendszert, a mintavételt, a puffert, a hangszínt és a render határait.

| RPP | Check / Próba |
| --- | --- |
| VDX7-REAPER-validation-20261012 | Set tracks to Classic and Clean. Save, restart, verify each mode and render each track solo. / Állítsd be külön a Classic és Clean módot. Mentés és újraindítás után ellenőrizd a módokat, majd rendereld a sávokat egyenként. |
| VDX7-multi-instance-check | Eight instances. Edit one and verify the other seven after reload. / Nyolc példányból egyet módosíts, visszatöltés után ellenőrizd a többi hetet. |
| VDX7-loader-check-2026-09-24 | MONO, repeated note 0 must leave subsequent valid notes playable. / MONO módban a 0 ismétlése után szólaljanak meg az érvényes hangok. |
| VDX7-pedal-transport-check | Stop with sustain down, restart and check for stuck notes. / Állítsd le lenyomott pedállal, újraindítás után figyeld a beragadt hangokat. |
| VDX7-host-boundary-check | Compare natural release before item end with stop/reset. / Hasonlítsd össze az elem vége előtti lecsengést a leállítással. |
| note-range | Added final 11, 12, 120, 121 sequence. Only 12 and 120 should trigger voices. / A hozzáadott utolsó négy hangból csak a 12 és 120 indítson hangot. |

The four MID files are standalone alternatives. Run the four make*.py scripts
with Python 3 in a scratch copy to regenerate them. Use 136 BPM for mono probes.
The chord MID embeds 120 BPM. Keep 136 BPM for comparison with the RPP.
Export 24-bit PCM WAV with identical bounds including silence after release.
Run the command below from this folder. Peak and RMS combine channels.
The final half-second RMS helps compare tails. Inspect the waveform before
concluding that a release was cut short.

A négy MID külön is importálható. Másolatban futtasd a négy make*.py fájlt
Python 3-mal az újrageneráláshoz. A MONO próbák tempója 136 BPM. Az akkordos
MID 120 BPM-et tárol, az RPP-vel való összehasonlításhoz tartsd meg a 136 BPM-et.
Azonos időhatárokkal, lecsengés utáni csenddel exportálj 24 bites PCM WAV-ot.
A mappából futtatott parancs a csatornák közös csúcsát és RMS-ét, valamint az
utolsó fél másodperc RMS-ét méri. A lecsengés levágását a hullámformán ellenőrizd.

    python3 check_audio.py classic.wav clean.wav
