# Tests (hors SDK)

Depuis le dossier du SDK, avec le compilateur du système (`plugins/MPCrumble` = ce dépôt) :

    mkdir -p plugins/MPCrumble/build/test
    c++ -std=c++17 -O2 -include functional -Iframework -Iplugins/MPCrumble/src \
        -o plugins/MPCrumble/build/test/harness plugins/MPCrumble/tests/harness.cpp
    (cd plugins/MPCrumble && ./build/test/harness)   # détection, hauteur, presets, modules, CPU, live, Hilbert

    c++ -std=c++17 -fPIC -shared -O2 -Iframework -Iplugins/MPCrumble/src -o plugins/MPCrumble/build/test/mpcrumble.so plugins/MPCrumble/src/MPCrumble.cpp
    c++ -std=c++17 -fPIC -shared -O2 -Iframework -Iplugins/MPCrumble/ctrl/src -o plugins/MPCrumble/build/test/mpcrumble-ctrl.so plugins/MPCrumble/ctrl/src/MPCrumbleCtrl.cpp
    c++ -std=c++17 -O1 -Iframework -o plugins/MPCrumble/build/test/twolibs plugins/MPCrumble/tests/twolibs.cpp -ldl
    (cd plugins/MPCrumble && ./build/test/twolibs)   # Ctrl et l'effet chargés comme deux .so séparés (Linux)
