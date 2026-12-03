
import pandas as pd
import numpy as np

WINDOW_SIZE = 15
STRIDE_SIZE = 10
rows = []
for start in range(0, 100 - WINDOW_SIZE + 1, STRIDE_SIZE):
    print(start, start + WINDOW_SIZE)