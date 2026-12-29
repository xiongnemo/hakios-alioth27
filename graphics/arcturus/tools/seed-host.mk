# Called by build-seed-host.py in an unmodified engine checkout, not part of the device binary.
seedbench:
	$(CXX) $(CXXFLAGS) -Itools/mesa/air -I$(SEED_TMP) -Isrc -Itools -ffunction-sections -fdata-sections -DARCTURUS_ENGINE_CACHE_BUILD='"$(SEED_STAMP)"' -pthread -Wl,--gc-sections -o $(SEED_TMP)/seed-host $(SEED_TOOL) src/metallib.cpp src/texture.cpp $(SEED_TMP)/air_*.o $(SEED_LOWERINGS) $(HOSTLIBS)
