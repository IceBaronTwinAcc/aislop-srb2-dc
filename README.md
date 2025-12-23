Here it is! SRB2 Version 2.0.7 -- For SEGA Dreamcast!

This experimental fork of SRB2 is the first known running version of v2.0.7 for the Dreamcast. 

This should be compiled with the latest version of KallistiOS, which, at the time of writing, is Version 2.2.2.

You will have some bugs, this is a work in progress. Code is dirty and prototype-y, so let me know what you run into.

Building for Dreamcast

1. Install KallistiOS, and make sure you have SDL1.2 set up. Shouldn't matter which DC port of SDL1.2 you use.

2. Grab an [Installer](https://files.srb2.org/srb2.org/history/FinalDemo1094.exe) or prior installation of SRB2 1.09.4 FinalDemo, and extract the game assets to the root of this project's folder. (srb2.srb, the wads, etc. You don't need the .exes, or dlls, though.)

3. cd src

4. make DC=1 (DEBUGMODE=1 DEBUG=1 for Debug)

5. Your .elf will be generated in /bin/DC/Release (or Debug if debug build)

6. Load the .elf with your preferred method (Generate a CDI using the project folder as the asset directory if you like,or stream the game using a Serial Coder's Cable, or Broadband Adapter with DC-TOOL, also pointing to the project root as the asset dir)

    6a. It should be noted that /pc is currently the default prefix, for debugging with a Coder's Cable or BBA. If you want a CDI, you'll have to change the default directory to /cd.



Special thanks to:

JN64 for his Doom64-dc project, whose homework I definitely didn't copy.

SSNTails for SRB2 32x, as a motivator for making a less embarrassing Dreamcast port

Bruceleeto for giving me his secrets and pointing me in the right direction every now and again

Falco Girgis for his love of GAINZ

My extreme guilt for not working on RuneCast enough, which motivated me to do this, so I could learn more, before returning to it.


http://www.srb2.org