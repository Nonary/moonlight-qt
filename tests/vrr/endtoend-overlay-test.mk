DEFAULT_TIMING_TEST_DIRECTORY ?= .
ENDTOEND_OVERLAY_OUTPUT ?= $@
.PHONY: endtoend-overlay-test
endtoend-overlay-test: $(DEFAULT_TIMING_TEST_DIRECTORY)/tst_endtoenddeckoverlay.cpp $(OBJECTS)
	$(CXX) $(CXXFLAGS) $(INCPATH) -fno-access-control -c $< -o endtoend-overlay-test.o
	$(CXX) $(CXXFLAGS) $(INCPATH) -Dmain=original_moonlight_main -c $(firstword $(filter %/main.cpp,$(SOURCES))) -o endtoend-overlay-app-main.o
	$(LINK) $(LFLAGS) -o $(ENDTOEND_OVERLAY_OUTPUT) endtoend-overlay-test.o endtoend-overlay-app-main.o $(filter-out release/main.o,$(OBJECTS)) $(LIBS)
