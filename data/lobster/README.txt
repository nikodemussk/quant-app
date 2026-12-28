Put LOBSTER files here (lobsterdata.com > Info > Data Samples, or your own LOBSTER account).
Unzip them so each day is a pair of files like:
  AAPL_2012-06-21_34200000_57600000_message_10.csv
  AAPL_2012-06-21_34200000_57600000_orderbook_10.csv
Then run:  backtest --dir data/lobster --out results
